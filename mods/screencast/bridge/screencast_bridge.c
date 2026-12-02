// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * screencast_bridge — goggles side of the Screen Cast mod.
 *
 *   core.display (GUI plane) ─ screencap.req/.bgra ─► screencap.c
 *                                                     │
 *                                         framing + FRAM record
 *                                                     ▼
 *                                              usb_bulk (tgv)
 *                                                     ▼
 *                                              PC (tg screencast, browser)
 *
 * Started from the More menu or by a launch request (tg dev open screencast,
 * or the PC through core.link). Once it owns the video interface it writes
 * its pid to $TG_RUN_DIR/ready. Writes only $TG_RUN_DIR; never /system or
 * /vendor. The bridge does not take over the display: the goggles keep
 * showing whatever they were showing, and we just mirror it out.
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
#include <time.h>
#include <unistd.h>

#include "bridge.h"
#include "tg_contract.h"

/* ---- options ------------------------------------------------------------ */
static int opt_scale = 2;           /* 1 | 2 | 4 */
static int opt_fps = 15;            /* 1..60 */
static int opt_once = 0;            /* exit on first client disconnect */
static int opt_log_only = 0;        /* -L: no USB; log capture rate for timing tests */
static uint32_t opt_pixfmt = SCREENCAST_PIXFMT_BGRA;  /* 1=BGRA, 3=MJPEG */
static int opt_quality = 85;        /* MJPEG quality 1..100 */

/* ---- globals ------------------------------------------------------------ */
static FILE *g_log;
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_tx_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_exit;
static int g_cfd = -1;              /* protocol end of the bulk socketpair */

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
                     d && *d ? d : TG_PATH_RUN "/screencast", name);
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

/* Send one tagged record under the TX lock. body_len may be 0; body may be NULL. */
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

/* Send a FRAM header + payload (BGRA) as one framed record. */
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

/* Parse one incoming record from the client. Returns 1 record, 0 timeout, -1 end. */
static int recv_record(int fd, char tag[4], uint8_t *body, size_t cap, size_t *body_len) {
    uint32_t prefix;
    if (read_all_fd(fd, &prefix, 4, 2000) < 0) return -1;
    uint32_t len = ntohl(prefix);
    if (len < 4 || len > SCREENCAST_MAX_RECORD) {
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

/* ---- HELO/INFO ---------------------------------------------------------- */

static int send_info(int w, int h, int fps, uint32_t pixfmt) {
    uint8_t body[6 * 4];
    uint32_t vals[6] = {
        (uint32_t)w, (uint32_t)h,
        (uint32_t)fps, 1u,
        pixfmt, SCREENCAST_PROTO_VERSION
    };
    for (int i = 0; i < 6; i++) {
        uint32_t v = htonl(vals[i]);
        memcpy(body + i * 4, &v, 4);
    }
    return send_record("INFO", body, sizeof body);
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

/* ---- main loop ---------------------------------------------------------- */

static int parse_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--scale") && i + 1 < argc) opt_scale = atoi(argv[++i]);
        else if (!strncmp(a, "--scale=", 8)) opt_scale = atoi(a + 8);
        else if (!strcmp(a, "--fps") && i + 1 < argc) opt_fps = atoi(argv[++i]);
        else if (!strncmp(a, "--fps=", 6)) opt_fps = atoi(a + 6);
        else if (!strcmp(a, "--once")) opt_once = 1;
        else if (!strcmp(a, "-L") || !strcmp(a, "--log-only")) opt_log_only = 1;
        else if (!strncmp(a, "--pixfmt=", 9)) {
            const char *v = a + 9;
            if (!strcmp(v, "bgra") || !strcmp(v, "BGRA")) opt_pixfmt = SCREENCAST_PIXFMT_BGRA;
            else if (!strcmp(v, "mjpeg") || !strcmp(v, "MJPEG") || !strcmp(v, "jpeg"))
                opt_pixfmt = SCREENCAST_PIXFMT_MJPEG;
            else { fprintf(stderr, "bad --pixfmt=%s\n", v); return -1; }
        }
        else if (!strncmp(a, "--quality=", 10)) opt_quality = atoi(a + 10);
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            fprintf(stderr, "usage: screencast_bridge [--scale 1|2|4] [--fps N] [--pixfmt=bgra|mjpeg] [--quality=N] [--once] [-L]\n");
            return -1;
        } else {
            fprintf(stderr, "unknown arg: %s\n", a);
            return -1;
        }
    }
    if (opt_fps < 1) opt_fps = 1;
    if (opt_fps > 60) opt_fps = 60;
    if (opt_quality < 1) opt_quality = 1;
    if (opt_quality > 100) opt_quality = 100;
    return 0;
}

static int session(void) {
    shot_t shot = {0};
    if (screencap_init(opt_scale) < 0) return -1;

    /* Log-only mode: capture and measure; no USB. For timing tests. */
    if (opt_log_only) {
        uint64_t t0 = now_us();
        int frames = 0;
        while (!g_exit && frames < 60) {
            if (screencap_fetch(&shot, 2000) < 0) break;
            frames++;
        }
        uint64_t dt = now_us() - t0;
        vlog("log-only: %d frames in %llu us (%.2f fps)",
             frames, (unsigned long long)dt, frames * 1e6 / (double)dt);
        screencap_free(&shot);
        return 0;
    }

    /* Wait for the USB endpoints to appear (tg-usbd creates them during a boot). */
    for (int i = 0; !bulk_ready() && i < 50 && !g_exit; i++) {
        struct timespec ts = { 0, 100 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    if (!bulk_ready()) { vlog("usb endpoints not up (tg-usbd?); exiting"); return -1; }

    g_cfd = bulk_open();
    if (g_cfd < 0) { vlog("bulk_open: %s", strerror(errno)); return -1; }
    write_ready();
    vlog("bridge up, waiting for client (scale=%d fps=%d)", opt_scale, opt_fps);

    /* Wait for HELO. */
    char tag[4];
    static uint8_t body[1024];
    size_t body_len;
    for (;;) {
        if (g_exit) return 0;
        if (recv_record(g_cfd, tag, body, sizeof body, &body_len) <= 0) {
            /* Keep listening until the host arrives (bulk pump feeds bytes). */
            if (g_exit) return 0;
            struct pollfd pfd = { .fd = g_cfd, .events = POLLIN };
            if (poll(&pfd, 1, 500) < 0 && errno != EINTR) return -1;
            if (pfd.revents & (POLLHUP | POLLERR)) return -1;
            continue;
        }
        if (!memcmp(tag, "HELO", 4)) {
            /* HELO = [u32 version_be][u32 want_pixfmt_be]. want_pixfmt lets a
             * client that didn't launch the bridge pick the format at session
             * start, so a Receive tab in the web UI can get MJPEG without
             * relaunching. 0 or an unknown value means "keep whatever the CLI
             * asked for" (opt_pixfmt). */
            if (body_len >= 8) {
                uint32_t want;
                memcpy(&want, body + 4, 4);
                want = ntohl(want);
                if (want == SCREENCAST_PIXFMT_BGRA || want == SCREENCAST_PIXFMT_MJPEG) {
                    if (want != opt_pixfmt) {
                        vlog("HELO: client requested pixfmt=%u (was %u); switching",
                             want, opt_pixfmt);
                        opt_pixfmt = want;
                    }
                }
            }
            break;
        }
        vlog("protocol: expected HELO, got %.4s; closing", tag);
        return -1;
    }
    vlog("client connected; starting cast");

    /* Init MJPEG encoder if asked. Fall back to BGRA on failure. */
    if (opt_pixfmt == SCREENCAST_PIXFMT_MJPEG) {
        if (mjpeg_init(opt_quality) < 0) {
            vlog("mjpeg init failed; falling back to BGRA");
            opt_pixfmt = SCREENCAST_PIXFMT_BGRA;
        }
    }

    /* INFO + first frame. */
    if (send_info(TG_SCREEN_W / opt_scale, TG_SCREEN_H / opt_scale, opt_fps,
                  opt_pixfmt) < 0) {
        vlog("send_info failed"); return -1;
    }

    const uint64_t period_us = 1000000u / (uint64_t)opt_fps;
    uint64_t next = now_us();
    uint64_t sent = 0, last_log = now_us();

    while (!g_exit) {
        /* Drain any pending PC messages non-blockingly. */
        struct pollfd pfd = { .fd = g_cfd, .events = POLLIN };
        while (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
            if (recv_record(g_cfd, tag, body, sizeof body, &body_len) <= 0) {
                vlog("client gone"); goto done;
            }
            if (!memcmp(tag, "PING", 4) && body_len >= 8) {
                uint8_t pong[16];
                memcpy(pong, body, 8);                             /* echo pc_us */
                uint64_t du = now_us();
                uint64_t du_be = ((uint64_t)htonl((uint32_t)(du >> 32)) << 32) |
                                  (uint64_t)htonl((uint32_t)(du & 0xFFFFFFFFu));
                memcpy(pong + 8, &du_be, 8);
                send_record("PONG", pong, sizeof pong);
            } else if (!memcmp(tag, "QUIT", 4)) {
                vlog("client QUIT"); goto done;
            } else {
                vlog("protocol: unexpected %.4s", tag);
            }
            pfd.revents = 0;
        }

        /* Pace. */
        uint64_t t = now_us();
        if (t < next) {
            uint64_t s = next - t;
            if (s > 50000) s = 50000;                              /* responsive to signals */
            struct timespec ts = { 0, (long)(s * 1000) };
            nanosleep(&ts, NULL);
            continue;
        }
        next += period_us;
        if (next < t) next = t + period_us;                        /* fell behind */

        int rc = screencap_fetch(&shot, 500);
        if (rc == -EAGAIN) continue;                               /* core.display refused; retry */
        if (rc < 0) { vlog("screencap_fetch: %d; exiting", rc); break; }

        if (opt_pixfmt == SCREENCAST_PIXFMT_MJPEG) {
            uint8_t *jpg = NULL; size_t jpg_len = 0;
            if (mjpeg_encode_bgra(shot.bgra, shot.w, shot.h, &jpg, &jpg_len) < 0) {
                vlog("mjpeg encode failed; skipping frame");
                continue;
            }
            int send_rc = send_frame(shot.pts_us, 1u /* key */, jpg, jpg_len);
            free(jpg);
            if (send_rc < 0) { vlog("send_frame: client gone"); break; }
        } else {
            if (send_frame(shot.pts_us, 1u /* key: always for BGRA */,
                            shot.bgra, (size_t)shot.w * (size_t)shot.h * 4u) < 0) {
                vlog("send_frame: client gone");
                break;
            }
        }
        sent++;

        if (now_us() - last_log > 5000000u) {
            vlog("cast: %llu frames in last 5s", (unsigned long long)sent);
            sent = 0;
            last_log = now_us();
        }
    }
done:
    screencap_free(&shot);
    return 0;
}

int main(int argc, char **argv) {
    install_signals();
    if (parse_args(argc, argv) < 0) return 2;

    /* Log file alongside pcdisplay's convention. */
    mkdir(tmp_path(""), 0755);                                     /* best-effort */
    g_log = fopen(tmp_path("bridge.log"), "w");

    int rc = session();
    bulk_close();
    if (g_log) fclose(g_log);
    return rc;
}
