// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * dronecast_bridge — goggles side of the Drone Cast mod.
 *
 *   dji_sw_uav ─ datagrams ─► /tmp/liveview_to_wifi ─► SOCK_DGRAM reader
 *                                                     │
 *                                       FRAM record (pixfmt 4, H.264)
 *                                                     ▼
 *                                              usb_bulk (tgv)
 *                                                     ▼
 *                                              PC (tg screencast, browser)
 *
 * Experimental. Two pieces are not yet confirmed on hardware:
 *   1. The entry point that starts the LiveView state machine. dronecast
 *      _liveview.c tries a handful of plausible C symbols; the production
 *      trigger is C++ and may need the shared_ptr<MsPublicResource> path.
 *   2. The datagram registration handshake with dji_sw_uav. We bind an
 *      abstract AF_UNIX address and send a zero-length sendto to register
 *      as a client; the real DJI daemons may want a protobuf or TLV subscribe
 *      message instead. See docs/liveview-tap.md.
 *
 * Writes only $TG_RUN_DIR (default run/dronecast). Never touches /system,
 * /vendor, or any DJI self-test path. The bridge does not take over the
 * display: the goggles keep showing whatever they were showing, and we just
 * forward the drone video out over USB.
 *
 * Wire format: see bridge.h.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "bridge.h"
#include "dronecast_liveview.h"
#include "tg_contract.h"

/* ---- options ------------------------------------------------------------ */
static int opt_once = 0;
static const char *opt_sock = "/tmp/liveview_to_wifi";
static int opt_no_liveview = 0;   /* --no-liveview: skip the state-machine trigger (for sniffing) */

/* ---- globals ------------------------------------------------------------ */
static FILE *g_log;
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_tx_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_exit;
static int g_cfd = -1;
static int g_sock_fd = -1;
static int g_liveview_on = 0;

uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

const char *tmp_path(const char *name) {
    static struct { const char *name; char path[256]; } cache[8];
    for (int i = 0; i < 8; i++) {
        if (cache[i].name == name) return cache[i].path;
        if (!cache[i].name) {
            const char *d = getenv("TG_RUN_DIR");
            snprintf(cache[i].path, sizeof(cache[i].path), "%s/%s",
                     d && *d ? d : TG_PATH_RUN "/dronecast", name);
            cache[i].name = name;
            return cache[i].path;
        }
    }
    return name;
}

void vlog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&g_log_mu);
    fprintf(stderr, "[tinkerglass] %s\n", buf);
    if (g_log) {
        fprintf(g_log, "%llu %s\n", (unsigned long long)(now_us() / 1000), buf);
        fflush(g_log);
    }
    pthread_mutex_unlock(&g_log_mu);
}

/* ---- client I/O --------------------------------------------------------- */

static int write_all_fd(int fd, const void *p, size_t n) {
    const uint8_t *b = p;
    while (n) {
        if (g_exit) return -1;
        ssize_t w = send(fd, b, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = { .fd = fd, .events = POLLOUT };
            if (poll(&pfd, 1, 500) <= 0) return -1;
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
            continue;
        }
        if (w <= 0) return -1;
        b += w; n -= (size_t)w;
    }
    return 0;
}

static int read_all_fd(int fd, void *p, size_t n, int timeout_ms) {
    uint8_t *b = p;
    uint64_t deadline = now_us() + (uint64_t)timeout_ms * 1000u;
    while (n) {
        if (g_exit) return -1;
        uint64_t t = now_us();
        if (t >= deadline) return -1;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int ms = (int)((deadline - t + 999) / 1000);
        int r;
        do { r = poll(&pfd, 1, ms); } while (r < 0 && errno == EINTR && !g_exit);
        if (r <= 0) return -1;
        if (!(pfd.revents & POLLIN)) return -1;
        ssize_t got = recv(fd, b, n, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return -1;
        b += got; n -= (size_t)got;
    }
    return 0;
}

static int send_record(const char tag[4], const void *body, size_t body_len) {
    pthread_mutex_lock(&g_tx_mu);
    if (g_cfd < 0) { pthread_mutex_unlock(&g_tx_mu); return -1; }
    uint32_t payload = (uint32_t)(4 + body_len);
    uint32_t prefix = htonl(payload);
    int rc = 0;
    if (write_all_fd(g_cfd, &prefix, 4) < 0) rc = -1;
    else if (write_all_fd(g_cfd, tag, 4) < 0) rc = -1;
    else if (body_len && write_all_fd(g_cfd, body, body_len) < 0) rc = -1;
    if (rc < 0) shutdown(g_cfd, SHUT_RDWR);
    pthread_mutex_unlock(&g_tx_mu);
    return rc;
}

static int send_frame(uint64_t pts_us, uint32_t flags, const uint8_t *data, size_t len) {
    pthread_mutex_lock(&g_tx_mu);
    if (g_cfd < 0) { pthread_mutex_unlock(&g_tx_mu); return -1; }
    uint8_t head[4 + 8 + 4];
    memcpy(head, "FRAM", 4);
    uint64_t pts_be = ((uint64_t)htonl((uint32_t)(pts_us >> 32)) << 32) |
                       (uint64_t)htonl((uint32_t)(pts_us & 0xFFFFFFFFu));
    uint32_t flags_be = htonl(flags);
    memcpy(head + 4, &pts_be, 8);
    memcpy(head + 12, &flags_be, 4);
    uint32_t payload = (uint32_t)(sizeof head + len);
    uint32_t prefix = htonl(payload);
    int rc = 0;
    if (write_all_fd(g_cfd, &prefix, 4) < 0) rc = -1;
    else if (write_all_fd(g_cfd, head, sizeof head) < 0) rc = -1;
    else if (len && write_all_fd(g_cfd, data, len) < 0) rc = -1;
    if (rc < 0) shutdown(g_cfd, SHUT_RDWR);
    pthread_mutex_unlock(&g_tx_mu);
    return rc;
}

static int recv_record(int fd, char tag[4], uint8_t *body, size_t cap, size_t *body_len) {
    uint32_t prefix;
    if (read_all_fd(fd, &prefix, 4, 2000) < 0) return -1;
    uint32_t len = ntohl(prefix);
    if (len < 4 || len > DRONECAST_MAX_RECORD) {
        vlog("protocol: bogus record length %u", len);
        return -1;
    }
    if (read_all_fd(fd, tag, 4, 2000) < 0) return -1;
    size_t bl = len - 4;
    if (bl > cap) {
        vlog("protocol: record body %zu > cap %zu", bl, cap);
        return -1;
    }
    if (bl && read_all_fd(fd, body, bl, 2000) < 0) return -1;
    *body_len = bl;
    return 1;
}

/* ---- INFO --------------------------------------------------------------- */
/*
 * We don't know the drone stream's width/height/fps at startup — those live
 * in the H.264 SPS the PC will decode. Send placeholders (1920x1080@60) and
 * let the PC side trust the bitstream for the real geometry. pixfmt 4 tells
 * the PC this is raw LiveView H.264, not screencast's framebuffer H.264.
 */
static int send_info(void) {
    uint8_t body[6 * 4];
    uint32_t vals[6] = {
        1920u, 1080u,
        60u, 1u,
        DRONECAST_PIXFMT_H264_LIVEVIEW, DRONECAST_PROTO_VERSION
    };
    for (int i = 0; i < 6; i++) {
        uint32_t v = htonl(vals[i]);
        memcpy(body + i * 4, &v, 4);
    }
    return send_record("INFO", body, sizeof body);
}

/* ---- liveview socket ---------------------------------------------------- */
/*
 * Open a SOCK_DGRAM client, bind an abstract AF_UNIX address so dji_sw_uav
 * can reply, and send a zero-length registration datagram at the server. The
 * real registration handshake is not yet known: a protobuf or TLV subscribe
 * message may be required. If that turns out to be the case, this is the
 * place to add it — the socket stays open after registration.
 */
static int liveview_sock_open(void) {
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (s < 0) { vlog("liveview: socket: %s", strerror(errno)); return -1; }

    struct sockaddr_un local = {0};
    local.sun_family = AF_UNIX;
    snprintf(local.sun_path + 1, sizeof(local.sun_path) - 1,
             "dronecast_%d", (int)getpid());
    socklen_t local_len = (socklen_t)(sizeof(sa_family_t) + 1 +
                                      strlen(local.sun_path + 1));
    if (bind(s, (struct sockaddr *)&local, local_len) < 0) {
        vlog("liveview: bind abstract: %s", strerror(errno));
        close(s);
        return -1;
    }

    struct sockaddr_un srv = {0};
    srv.sun_family = AF_UNIX;
    strncpy(srv.sun_path, opt_sock, sizeof(srv.sun_path) - 1);

    /* Zero-length register. Receive timeout so the main loop stays responsive. */
    if (sendto(s, "", 0, 0, (struct sockaddr *)&srv, sizeof srv) < 0) {
        vlog("liveview: register sendto(%s): %s", opt_sock, strerror(errno));
        close(s);
        return -1;
    }
    struct timeval tv = { 1, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    return s;
}

/* ---- signals ------------------------------------------------------------ */

static void on_signal(int sig) { (void)sig; g_exit = 1; }

static void install_signals(void) {
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    struct sigaction ign = {0};
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, NULL);
}

/* ---- ready file (lets core.link's Launch resolve) ----------------------- */

static void write_ready(void) {
    int fd = open(tmp_path("ready"), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    char d[32];
    int n = snprintf(d, sizeof d, "%d\n", (int)getpid());
    (void)!write(fd, d, (size_t)n);
    close(fd);
}

/* ---- args --------------------------------------------------------------- */

static int parse_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--once")) opt_once = 1;
        else if (!strcmp(a, "--no-liveview")) opt_no_liveview = 1;
        else if (!strncmp(a, "--sock=", 7)) opt_sock = a + 7;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            fprintf(stderr, "usage: dronecast_bridge [--once] [--no-liveview] [--sock=/tmp/liveview_to_wifi]\n");
            return -1;
        } else {
            fprintf(stderr, "unknown arg: %s\n", a);
            return -1;
        }
    }
    return 0;
}

/* ---- session ------------------------------------------------------------ */

static int session(void) {
    /* Wait for the USB endpoints (tg-usbd creates them during a boot). */
    for (int i = 0; !bulk_ready() && i < 50 && !g_exit; i++) {
        struct timespec ts = { 0, 100 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    if (!bulk_ready()) { vlog("usb endpoints not up (tg-usbd?); exiting"); return -1; }

    g_cfd = bulk_open();
    if (g_cfd < 0) { vlog("bulk_open: %s", strerror(errno)); return -1; }
    write_ready();
    vlog("bridge up, waiting for client (sock=%s)", opt_sock);

    /* Wait for HELO. */
    char tag[4];
    static uint8_t body[1024];
    size_t body_len;
    for (;;) {
        if (g_exit) return 0;
        if (recv_record(g_cfd, tag, body, sizeof body, &body_len) <= 0) {
            if (g_exit) return 0;
            struct pollfd pfd = { .fd = g_cfd, .events = POLLIN };
            if (poll(&pfd, 1, 500) < 0 && errno != EINTR) return -1;
            if (pfd.revents & (POLLHUP | POLLERR)) return -1;
            continue;
        }
        if (!memcmp(tag, "HELO", 4)) break;
        vlog("protocol: expected HELO, got %.4s; closing", tag);
        return -1;
    }
    vlog("client connected; starting LiveView");

    /* Trigger LiveView unless the operator told us to skip it (sniffing mode). */
    if (!opt_no_liveview) {
        int rc = liveview_start();
        if (rc < 0) {
            vlog("liveview_start=%d; forwarding anyway (already-on, or sniff mode)", rc);
        } else {
            g_liveview_on = 1;
        }
    }

    /* Open the datagram socket. */
    g_sock_fd = liveview_sock_open();
    if (g_sock_fd < 0) {
        vlog("liveview_sock_open failed; cannot forward");
        return -1;
    }
    vlog("liveview socket open fd=%d", g_sock_fd);

    if (send_info() < 0) {
        vlog("send_info failed"); return -1;
    }

    /* Forward loop: recv one datagram, ship as FRAM. The DGRAM boundary gives
     * us one record per message; if dji_sw_uav sends length-prefixed NALs
     * instead of raw Annex-B per-datagram, the PC side strips the prefix. */
    static uint8_t dgram[65536];
    uint64_t frames = 0, last_log = now_us();
    struct pollfd pfd[2] = {
        { .fd = g_sock_fd, .events = POLLIN },
        { .fd = g_cfd,     .events = POLLIN },
    };

    while (!g_exit) {
        int pr = poll(pfd, 2, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            vlog("poll: %s", strerror(errno));
            break;
        }

        /* Drain PC messages (PING/QUIT) non-blockingly. */
        if (pr > 0 && (pfd[1].revents & POLLIN)) {
            if (recv_record(g_cfd, tag, body, sizeof body, &body_len) <= 0) {
                vlog("client gone"); break;
            }
            if (!memcmp(tag, "PING", 4) && body_len >= 8) {
                uint8_t pong[16];
                memcpy(pong, body, 8);
                uint64_t du = now_us();
                uint64_t du_be = ((uint64_t)htonl((uint32_t)(du >> 32)) << 32) |
                                  (uint64_t)htonl((uint32_t)(du & 0xFFFFFFFFu));
                memcpy(pong + 8, &du_be, 8);
                send_record("PONG", pong, sizeof pong);
            } else if (!memcmp(tag, "QUIT", 4)) {
                vlog("client QUIT"); break;
            } else {
                vlog("protocol: unexpected %.4s", tag);
            }
        }
        if (pfd[1].revents & (POLLHUP | POLLERR | POLLNVAL)) {
            vlog("client fd closed"); break;
        }

        /* Pump datagrams. */
        if (pr > 0 && (pfd[0].revents & POLLIN)) {
            ssize_t n = recv(g_sock_fd, dgram, sizeof dgram, 0);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
                vlog("recv: %s", strerror(errno));
                break;
            }
            if (n == 0) continue;
            /* flags=0: we don't know which datagrams carry IDR until the PC
             * parses NAL types. Setting flag 1=key would lie for P-frames. */
            if (send_frame(now_us(), 0u, dgram, (size_t)n) < 0) {
                vlog("send_frame: client gone"); break;
            }
            frames++;
        }

        if (now_us() - last_log > 5000000u) {
            vlog("forwarded %llu datagrams in last 5s", (unsigned long long)frames);
            frames = 0;
            last_log = now_us();
        }
    }

    return 0;
}

int main(int argc, char **argv) {
    install_signals();
    if (parse_args(argc, argv) < 0) return 2;

    mkdir(tmp_path(""), 0755);                                     /* best-effort */
    g_log = fopen(tmp_path("bridge.log"), "w");

    int rc = session();

    if (g_sock_fd >= 0) close(g_sock_fd);
    if (g_liveview_on) liveview_stop();
    bulk_close();
    if (g_log) fclose(g_log);
    return rc;
}
