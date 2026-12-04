// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * wlvdectap_bridge — pre-decoder drone-video tap for tinkerglass.
 *
 *   drone RF ──► sdrs_agent ──► WL channel (libOmxWlVdecSource.so)
 *                                    │
 *                                wl_recv() ◄── this mod dlopens the lib
 *                                    │
 *                              FRAM record (pixfmt 5, H.264)
 *                                    ▼
 *                              usb_bulk (tgv) ──► PC
 *
 * Experimental. Two unknowns that must be settled on hardware before this
 * mod can actually move bits: the real signatures of duss_wl_*, and the
 * channel's data_type/tunnel_id/codec constants. See
 * mods/wlvdectap/bridge/wlvdectap_duss_wl.c and docs/liveview-tap.md.
 *
 * Why this mod exists next to mods/dronecast/: dronecast consumes the
 * /tmp/liveview_to_wifi datagram socket that dji_sw_uav publishes for
 * WiFi-share clients. That path may inherit DJI's share-stream downscale
 * (likely 30fps / sub-1080p). wlvdectap taps the same wire-level channel
 * dji_media_server decodes, so whatever full-res 60fps the goggles can
 * show is what this mod can forward.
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

static int opt_once = 0;

static FILE *g_log;
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_tx_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_exit;
static int g_cfd = -1;
static int g_wl_on = 0;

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
                     d && *d ? d : TG_PATH_RUN "/wlvdectap", name);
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
    if (len < 4 || len > WLVDECTAP_MAX_RECORD) {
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

static int send_info(void) {
    uint8_t body[6 * 4];
    uint32_t vals[6] = {
        1920u, 1080u,
        60u, 1u,
        WLVDECTAP_PIXFMT_H264_WL, WLVDECTAP_PROTO_VERSION
    };
    for (int i = 0; i < 6; i++) {
        uint32_t v = htonl(vals[i]);
        memcpy(body + i * 4, &v, 4);
    }
    return send_record("INFO", body, sizeof body);
}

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

static void write_ready(void) {
    int fd = open(tmp_path("ready"), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    char d[32];
    int n = snprintf(d, sizeof d, "%d\n", (int)getpid());
    (void)!write(fd, d, (size_t)n);
    close(fd);
}

static int parse_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--once")) opt_once = 1;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            fprintf(stderr, "usage: wlvdectap_bridge [--once]\n");
            return -1;
        } else {
            fprintf(stderr, "unknown arg: %s\n", a);
            return -1;
        }
    }
    return 0;
}

static int session(void) {
    for (int i = 0; !bulk_ready() && i < 50 && !g_exit; i++) {
        struct timespec ts = { 0, 100 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    if (!bulk_ready()) { vlog("usb endpoints not up (tg-usbd?); exiting"); return -1; }

    g_cfd = bulk_open();
    if (g_cfd < 0) { vlog("bulk_open: %s", strerror(errno)); return -1; }
    write_ready();
    vlog("bridge up, waiting for client");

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
    vlog("client connected; opening WL channel");

    int rc = wl_open();
    if (rc < 0) {
        vlog("wl_open=%d; cannot forward", rc);
        return rc;
    }
    g_wl_on = 1;

    if (send_info() < 0) {
        vlog("send_info failed");
        return -1;
    }

    static uint8_t aubuf[1 << 20];     /* 1 MiB per access unit should be plenty */
    uint64_t frames = 0, last_log = now_us();

    while (!g_exit) {
        /* Non-blocking drain of PC control messages. */
        struct pollfd pfd = { .fd = g_cfd, .events = POLLIN };
        while (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
            if (recv_record(g_cfd, tag, body, sizeof body, &body_len) <= 0) {
                vlog("client gone"); g_exit = 1; goto end_loop;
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
                vlog("client QUIT"); g_exit = 1; goto end_loop;
            } else {
                vlog("protocol: unexpected %.4s", tag);
            }
            pfd.revents = 0;
        }

        size_t got = 0;
        int rrc = wl_recv(aubuf, sizeof aubuf, &got, 200);
        if (rrc == -EAGAIN) continue;
        if (rrc < 0) { vlog("wl_recv=%d", rrc); break; }

        if (send_frame(now_us(), 0u, aubuf, got) < 0) {
            vlog("send_frame: client gone"); break;
        }
        frames++;

        if (now_us() - last_log > 5000000u) {
            vlog("forwarded %llu access units in last 5s", (unsigned long long)frames);
            frames = 0;
            last_log = now_us();
        }
    }
end_loop:
    return 0;
}

int main(int argc, char **argv) {
    install_signals();
    if (parse_args(argc, argv) < 0) return 2;

    mkdir(tmp_path(""), 0755);
    g_log = fopen(tmp_path("bridge.log"), "w");

    int rc = session();

    if (g_wl_on) wl_close();
    bulk_close();
    if (g_log) fclose(g_log);
    return rc;
}
