// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * screencast_bridge — goggles side of Screen Cast: the drone's video to a PC over USB or the network.
 *
 *   dji_media_server ── liveview channel (MDC, H.264) ──► liveview.c ──┐
 *   dji_media_server ── wireless-decoder channel (MDC, NV12) ─► drone.c ┴─► send
 *                                                                          │
 *                                          USB video interface, or TCP over the network mod's link
 *
 * Started by a launch request (tg screencast, the web panel, both through the control link)
 * or from the More menu. Arguments: "usb" serves over the USB video interface and ignores the
 * config; "toggle" stops a running bridge, or starts one when none runs; none: the network
 * mod's link when it is up or its mode is not off, else USB. A bridge that starts asks a
 * running one to exit first. USB: it takes the video interface (device/lib/usbvideo: one
 * program at a time; PC Display is not asked to exit), writes its pid to $TG_RUN_DIR/ready,
 * serves one PC and exits: when that PC leaves, or when none says HELO within FIRST_CLIENT_S.
 * Network: the network mod brings its link up (net_ask.c), the bridge listens on TCP and
 * answers UDP discovery (net.c), writes ready, and serves one PC at a time in a process of its
 * own, until stopped or NET_IDLE_S without a PC; it takes the link down only when it brought it
 * up. The source runs only while a PC is there. The bridge leaves the display alone; it
 * writes only its run dir. Wire format: bridge.h.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "bridge.h"
#include "net.h"
#include "net_ask.h"
#include "tg_contract.h"

#define FIRST_CLIENT_S TG_LIMIT_SCREENCAST_FIRST_CLIENT_S      /* a PC says HELO within this, else the interface goes back */
#define TAKEOVER_S TG_LIMIT_SCREENCAST_TAKEOVER_S              /* an older Screen Cast bridge has this long to exit */
#define SEND_STALL_MS TG_LIMIT_SCREENCAST_SEND_STALL_MS        /* the PC stopped reading: the session ends */
#define DRONE_DEFAULT_SCALE 2
#define DRONE_DEFAULT_FPS 30
#define DEFAULT_PORT 47800
#define DEFAULT_DISCOVERY_PORT 47801
#define CONFIG_MAX 4096
#define NET_HELO_S 5
#define NET_IDLE_S 1800
#define EXIT_WAIT_S 6
#define KIDS_STOP_MS 2000
#define MAX_KIDS 4

static FILE *g_log;
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_exit;
static atomic_int g_stop;              /* the session ends */
static char g_end[160];                /* why (first reason wins) */
static int g_cfd = -1;
static int g_live_used;                /* DJI's client library ran in this process */
static int g_net;
static int g_helo_s = FIRST_CLIENT_S;

uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

const char *tmp_path(const char *name) {
    static char p[4][256];
    static int i;
    const char *d = getenv("TG_RUN_DIR");
    char *out = p[i++ & 3];
    snprintf(out, sizeof p[0], "%s/%s", d && *d ? d : TG_PATH_RUN "/screencast", name);
    return out;
}

void vlog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&g_log_mu);
    fprintf(stderr, "[screencast] %s\n", buf);
    if (g_log) { fprintf(g_log, "%llu %s\n", (unsigned long long)(now_us() / 1000), buf); fflush(g_log); }
    pthread_mutex_unlock(&g_log_mu);
}

static void on_signal(int sig) { (void)sig; g_exit = 1; atomic_store(&g_stop, 1); }

/* ---- records ------------------------------------------------------------------------------ */

static void put32(uint8_t *p, uint32_t v) { v = htonl(v); memcpy(p, &v, 4); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return ntohl(v); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }

static int write_all(const void *data, size_t n) {
    const uint8_t *p = data;
    uint64_t deadline = now_us() + SEND_STALL_MS * 1000ull;
    while (n) {
        ssize_t w = send(g_cfd, p, n, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w > 0) { p += w; n -= (size_t)w; deadline = now_us() + SEND_STALL_MS * 1000ull; continue; }
        if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -1;
        uint64_t t = now_us();
        if (t >= deadline || g_exit) return -1;
        struct pollfd pf = { g_cfd, POLLOUT, 0 };
        poll(&pf, 1, (int)((deadline - t) / 1000) + 1);
    }
    return 0;
}

/* one record: tag, a fixed head, then data */
static int send_record(const char tag[4], const uint8_t *head, size_t head_n, const uint8_t *data, size_t data_n) {
    uint8_t pre[8];
    put32(pre, (uint32_t)(4 + head_n + data_n));
    memcpy(pre + 4, tag, 4);
    return write_all(pre, sizeof pre) < 0 || (head_n && write_all(head, head_n) < 0) || (data_n && write_all(data, data_n) < 0) ? -1 : 0;
}

static void send_done(const char *why) {
    send_record("DONE", (const uint8_t *)why, strlen(why), NULL, 0);
}

/* bytes from the PC, buffered: rx_more adds what arrives within ms (1), nothing (0), or the
 * stream ended (-1) */
static uint8_t g_rx[4096];
static size_t g_rx_n;

static int rx_more(int ms) {
    if (g_rx_n == sizeof g_rx) return -1;
    struct pollfd pf = { g_cfd, POLLIN, 0 };
    int r = poll(&pf, 1, ms);
    if (r < 0) return errno == EINTR ? 0 : -1;
    if (r == 0) return 0;
    ssize_t n = recv(g_cfd, g_rx + g_rx_n, sizeof g_rx - g_rx_n, 0);
    if (n < 0) return errno == EINTR || errno == EAGAIN ? 0 : -1;
    if (n == 0) return -1;
    g_rx_n += (size_t)n;
    return 1;
}

static void rx_drop(size_t n) {
    memmove(g_rx, g_rx + n, g_rx_n - n);
    g_rx_n -= n;
}

/* Skip the bytes before a HELO (an earlier session's leftovers); its body, or -1. */
static int await_hello(uint8_t body[SCREENCAST_HELO_BODY], uint64_t deadline) {
    static const uint8_t magic[8] = { 0, 0, 0, 4 + SCREENCAST_HELO_BODY, 'H', 'E', 'L', 'O' };
    size_t skipped = 0;
    while (!g_exit) {
        size_t at = 0;
        while (at + sizeof magic <= g_rx_n && memcmp(g_rx + at, magic, sizeof magic)) at++;
        if (at + sizeof magic <= g_rx_n) {               /* a whole magic: the bytes before it are stale */
            if (at) { skipped += at; rx_drop(at); }
            if (sizeof magic + SCREENCAST_HELO_BODY <= g_rx_n) {
                memcpy(body, g_rx + sizeof magic, SCREENCAST_HELO_BODY);
                rx_drop(sizeof magic + SCREENCAST_HELO_BODY);
                if (skipped) vlog("skipped %zu bytes before HELO", skipped);
                return 0;
            }
        } else if (g_rx_n >= sizeof magic) {             /* keep a partial magic */
            size_t keep = sizeof magic - 1;
            skipped += g_rx_n - keep;
            rx_drop(g_rx_n - keep);
        }
        uint64_t t = now_us();
        if (t >= deadline) return -1;
        if (rx_more((int)((deadline - t) / 1000) + 1) < 0) return -1;
    }
    return -1;
}

/* A complete record from the buffer: 1 (tag, body), 0 not yet, -1 malformed. */
static int rx_record(char tag[4], uint8_t *body, size_t cap, size_t *len) {
    if (g_rx_n < 8) return 0;
    uint32_t n = get32(g_rx);
    if (n < 4 || n - 4 > cap) return -1;
    if (g_rx_n < 4 + (size_t)n) return 0;
    memcpy(tag, g_rx + 4, 4);
    *len = n - 4;
    memcpy(body, g_rx + 8, *len);
    rx_drop(4 + n);
    return 1;
}

/* ---- the session ---------------------------------------------------------------------------- */

static int g_fps;
static uint32_t g_pixfmt;
static int g_scale;                    /* the drone source: 1, 2 or 4 */
static int g_w, g_h;                   /* the drone source: the size of its frames */

static void end_session(const char *why) {
    if (!g_end[0]) snprintf(g_end, sizeof g_end, "%s", why);
    atomic_store(&g_stop, 1);
}

/* what one interval of a session sent, for the STAT record */
typedef struct {
    uint64_t due, lag, wmax, in0, drop0;
    uint32_t sent, bytes, minb, maxb, keys;
} acc_t;

static void acc_reset(acc_t *a, uint64_t in, uint64_t dropped) {
    memset(a, 0, sizeof *a);
    a->due = now_us() + 1000000u;
    a->in0 = in;
    a->drop0 = dropped;
}

static void acc_frame(acc_t *a, size_t n, int key, uint64_t lag, uint64_t write_us) {
    a->minb = a->sent && a->minb < n ? a->minb : (uint32_t)n;
    if (n > a->maxb) a->maxb = (uint32_t)n;
    a->sent++;
    a->bytes += (uint32_t)n;
    a->keys += (uint32_t)key;
    a->lag += lag;
    if (write_us > a->wmax) a->wmax = write_us;
}

/* once a second; in and dropped are the source's running totals */
static int stat_send(acc_t *a, uint64_t in, uint64_t dropped, uint32_t queue) {
    uint64_t t = now_us();
    if (t < a->due) return 0;
    uint8_t b[SCREENCAST_STAT_BODY];
    uint32_t ms = (uint32_t)((t - (a->due - 1000000u)) / 1000u);
    put64(b, t);
    put32(b + 8, ms);
    put32(b + 12, (uint32_t)(in - a->in0));
    put32(b + 16, a->sent);
    put32(b + 20, (uint32_t)(dropped - a->drop0));
    put32(b + 24, queue);
    put32(b + 28, a->bytes);
    put32(b + 32, a->minb);
    put32(b + 36, a->maxb);
    put32(b + 40, a->keys);
    put32(b + 44, a->sent ? (uint32_t)(a->lag / a->sent) : 0);
    put32(b + 48, (uint32_t)a->wmax);
    int r = send_record("STAT", b, sizeof b, NULL, 0);
    acc_reset(a, in, dropped);
    return r;
}

static int send_info(uint32_t nonce, int w, int h) {
    uint8_t info[SCREENCAST_INFO_BODY];
    put32(info, SCREENCAST_VERSION);
    put32(info + 4, nonce);
    put32(info + 8, (uint32_t)w);
    put32(info + 12, (uint32_t)h);
    put32(info + 16, (uint32_t)g_fps);
    put32(info + 20, g_pixfmt);
    return send_record("INFO", info, sizeof info, NULL, 0);
}

/* PING and QUIT, without waiting */
static void handle_pc(void) {
    char tag[4];
    uint8_t body[64];
    size_t len;
    int r;
    while (rx_more(0) > 0) {}
    while ((r = rx_record(tag, body, sizeof body, &len)) == 1) {
        if (!memcmp(tag, "PING", 4) && len >= 8) {
            uint8_t pong[16];
            memcpy(pong, body, 8);
            put64(pong + 8, now_us());
            if (send_record("PONG", pong, sizeof pong, NULL, 0) < 0) end_session("the PC stopped reading");
        } else if (!memcmp(tag, "QUIT", 4)) {
            end_session("the PC quit");
        }
    }
    if (r < 0) end_session("malformed record from the PC");
    struct pollfd pf = { g_cfd, POLLIN, 0 };
    if (poll(&pf, 1, 0) == 1 && rx_more(0) < 0) end_session("the PC is gone");
}

/* The liveview source: the access units go out as they come, nothing is encoded here. */
static void stream_h264(void) {
    unsigned long sent = 0, dropped = 0;
    uint64_t bytes = 0, delay = 0, report = now_us() + 5000000u;
    uint32_t seq = 0;
    acc_t acc;
    lv_counters_t c;
    liveview_counters(&c);
    acc_reset(&acc, c.callbacks, c.dropped);
    while (!atomic_load(&g_stop)) {
        handle_pc();
        liveview_counters(&c);
        if (stat_send(&acc, c.callbacks, c.dropped, c.queue) < 0) { end_session("the PC stopped reading"); break; }
        au_t au;
        int r = liveview_next(&au, 20);
        if (r < 0) { end_session("liveview: the media data service died"); break; }
        if (r == 0) continue;
        uint8_t head[12];
        put64(head, au.pts_us);
        put32(head + 8, seq++);
        uint64_t w0 = now_us();
        int bad = send_record("FRAM", head, sizeof head, au.data, au.n) < 0;
        acc_frame(&acc, au.n, au.key, now_us() - au.pts_us, now_us() - w0);
        delay += now_us() - au.pts_us;
        bytes += au.n;
        sent++;
        free(au.data);
        if (bad) { end_session("the PC stopped reading"); break; }
        if (now_us() >= report) {
            unsigned long d = c.dropped;
            vlog("%lu frames, %.1f Mbit/s in 5 s, %.1f ms from the encoder to the write, %lu dropped", sent,
                 (double)bytes * 8 / 5e6, sent ? (double)delay / (double)sent / 1000.0 : 0.0, d - dropped);
            dropped = d;
            sent = 0;
            bytes = delay = 0;
            report = now_us() + 5000000u;
        }
    }
    end_session("stopped");
}

/* The drone source: decoded NV12 frames as they come, thinned and scaled by the source. */
static void stream_nv12(void) {
    unsigned long sent = 0, dropped = 0;
    uint64_t bytes = 0, delay = 0, report = now_us() + 5000000u;
    uint32_t seq = 0;
    acc_t acc;
    lv_counters_t c;
    drone_counters(&c);
    acc_reset(&acc, c.callbacks, c.dropped);
    while (!atomic_load(&g_stop)) {
        handle_pc();
        drone_counters(&c);
        if (stat_send(&acc, c.callbacks, c.dropped, c.queue) < 0) { end_session("the PC stopped reading"); break; }
        dframe_t fr;
        int r = drone_next(&fr, 20);
        if (r < 0) { end_session("drone: the media data service died"); break; }
        if (r == 0) continue;
        if (fr.w != g_w || fr.h != g_h) {
            free(fr.data);
            end_session("drone: the video size changed");
            break;
        }
        uint8_t head[12];
        put64(head, fr.pts_us);
        put32(head + 8, seq++);
        uint64_t w0 = now_us();
        int bad = send_record("FRAM", head, sizeof head, fr.data, fr.n) < 0;
        acc_frame(&acc, fr.n, 1, now_us() - fr.pts_us, now_us() - w0);
        delay += now_us() - fr.pts_us;
        bytes += fr.n;
        sent++;
        free(fr.data);
        if (bad) { end_session("the PC stopped reading"); break; }
        if (now_us() >= report) {
            unsigned long d = c.dropped;
            vlog("%lu frames, %.1f Mbit/s in 5 s, %.1f ms from the callback to the write, %lu dropped", sent,
                 (double)bytes * 8 / 5e6, sent ? (double)delay / (double)sent / 1000.0 : 0.0, d - dropped);
            dropped = d;
            sent = 0;
            bytes = delay = 0;
            report = now_us() + 5000000u;
        }
    }
    end_session("stopped");
}

static int valid_scale(uint32_t s) {
    static const int ok[] = TG_LIMIT_SCREENCAP_SCALES;
    for (int i = 0; i < TG_LIMIT_SCREENCAP_SCALES_COUNT; i++) if ((uint32_t)ok[i] == s) return 1;
    return 0;
}

static void session(const char *refuse) {
    uint8_t h[SCREENCAST_HELO_BODY];
    if (await_hello(h, now_us() + g_helo_s * 1000000ull) < 0) {
        vlog(g_exit ? "stopped" : "no PC within %d s", g_helo_s);
        return;
    }
    uint32_t version = get32(h), nonce = get32(h + 4), pixfmt = get32(h + 8), scale = get32(h + 12), fps = get32(h + 16);
    char why[200];
    if (version != SCREENCAST_VERSION) {
        snprintf(why, sizeof why, "the PC speaks protocol %u, this bridge %u: update the mods or the PC side",
                 version, SCREENCAST_VERSION);
    } else if (refuse) {
        snprintf(why, sizeof why, "%s", refuse);
    } else if (pixfmt == SCREENCAST_PIXFMT_H264 && (scale || fps)) {
        snprintf(why, sizeof why, "the liveview stream has the size and rate the goggles encode it at: scale and fps must be 0");
    } else if ((pixfmt && pixfmt != SCREENCAST_PIXFMT_H264 && pixfmt != SCREENCAST_PIXFMT_NV12) ||
               (scale && !valid_scale(scale)) || fps > TG_LIMIT_SCREENCAST_FPS_MAX) {
        snprintf(why, sizeof why, "unsupported request: format %u, scale %u, %u fps", pixfmt, scale, fps);
    } else if (g_net && pixfmt == SCREENCAST_PIXFMT_NV12 && (scale ? scale : DRONE_DEFAULT_SCALE) != 4) {
        snprintf(why, sizeof why, "NV12 over the network needs --scale=4");
    } else {
        why[0] = 0;
    }
    g_pixfmt = pixfmt ? pixfmt : SCREENCAST_PIXFMT_H264;
    const int live = g_pixfmt == SCREENCAST_PIXFMT_H264;
    g_scale = live ? 1 : scale ? (int)scale : DRONE_DEFAULT_SCALE;
    g_fps = live ? TG_LIVEVIEW_FPS_HINT : fps ? (int)fps : DRONE_DEFAULT_FPS;
    g_w = TG_SCREEN_W / g_scale;
    g_h = TG_SCREEN_H / g_scale;
    if (!why[0]) {
        g_live_used = 1;       /* DJI's library may start binder threads even when the open fails */
        if (live) liveview_open(why, sizeof why);
        else if (drone_open(g_scale, g_fps, why, sizeof why) == 0) drone_peek_size(&g_w, &g_h);
    }
    if (send_info(nonce, g_w, g_h) < 0) { vlog("the PC is not reading"); return; }
    if (why[0]) {
        vlog("%s", why);
        send_done(why);
        return;
    }
    if (live) vlog("casting the liveview stream, H.264 %dx%d", TG_SCREEN_W, TG_SCREEN_H);
    else vlog("casting the drone's picture, NV12 %dx%d at up to %d fps", g_w, g_h, g_fps);
    if (live) { stream_h264(); liveview_close(); }
    else { stream_nv12(); drone_close(); }
    vlog("session ended: %s", g_end);
    if (!g_exit) send_done(g_end);
}

/* ---- the interface ------------------------------------------------------------------------ */

/* run-dir files holding a bridge's pid: "ready" while it serves (core.link waits for it), "bridge.pid" from
 * its start (a newer bridge finds it there, also while Wi-Fi is still coming up) */
static char g_ready[300], g_pidfile[300];

static pid_t read_pid(const char *path) {
    char b[16] = "";
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    (void)!read(fd, b, sizeof b - 1);
    close(fd);
    return (pid_t)atoi(b);
}

static void pid_write(char *path, size_t n, const char *name) {
    snprintf(path, n, "%s", tmp_path(name));
    char tmp[310], b[16];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int len = snprintf(b, sizeof b, "%d\n", (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    int ok = fd >= 0 && write(fd, b, (size_t)len) == len;
    if (fd >= 0 && close(fd) < 0) ok = 0;
    if (!ok || rename(tmp, path) < 0) {
        vlog("cannot write %s: %s", path, strerror(errno));
        unlink(tmp);
        path[0] = 0;
    }
}

static void pid_remove(const char *path) {
    if (path[0] && read_pid(path) == getpid()) unlink(path);
}

static void ready_write(void) { pid_write(g_ready, sizeof g_ready, "ready"); }

static void ready_remove(void) { pid_remove(g_ready); }

/* The video interface for this bridge: an older Screen Cast bridge is asked to exit; anyone
 * else keeps it. The fd, or -1 (logged). */
static int take_interface(void) {
    for (int i = 0; i < 50 && !bulk_ready() && !g_exit; i++) usleep(100000);
    if (!bulk_ready()) {
        vlog("the USB video interface is not there: the goggles are not in the tinkerglass USB mode");
        return -1;
    }
    uint64_t deadline = now_us() + TAKEOVER_S * 1000000ull;
    pid_t asked = 0;
    while (!g_exit) {
        char holder[96];
        int fd = bulk_open("screencast", holder, sizeof holder);
        if (fd >= 0) return fd;
        if (errno != EBUSY) { vlog("cannot open the USB video interface: %s", strerror(errno)); return -1; }
        int pid = 0;
        if (sscanf(holder, "screencast (pid %d)", &pid) != 1) {
            vlog("the USB video interface is in use by %s: close it first", holder[0] ? holder : "another program");
            return -1;
        }
        if (pid > 1 && pid != asked) { vlog("asking the running Screen Cast bridge (pid %d) to exit", pid); kill(pid, SIGTERM); asked = pid; }
        if (now_us() >= deadline) {
            if (pid > 1) kill(pid, SIGKILL);
            if (now_us() >= deadline + 3000000u) { vlog("the running Screen Cast bridge does not exit"); return -1; }
        }
        usleep(100000);
    }
    return -1;
}

static int bridge_alive(pid_t pid) {
    char path[48], buf[256];
    snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n < 15 || memcmp(buf, "screencast_brid", 15)) return 0;
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    const char *p = strrchr(buf, ')');
    return p && p[1] == ' ' && p[2] != 'Z' && p[2] != 'X';
}

/* A running bridge is asked to exit: 0 none, 1 it did, -1 it does not. */
static int take_over(void) {
    pid_t pid = read_pid(tmp_path("bridge.pid"));
    if (pid <= 1 || pid == getpid() || !bridge_alive(pid)) pid = read_pid(tmp_path("ready"));
    if (pid <= 1 || pid == getpid() || !bridge_alive(pid)) return 0;
    kill(pid, SIGTERM);
    uint64_t deadline = now_us() + EXIT_WAIT_S * 1000000ull;
    while (bridge_alive(pid) && now_us() < deadline && !g_exit) usleep(50000);
    return bridge_alive(pid) ? -1 : 1;
}

static int serve_usb(void) {
    g_cfd = take_interface();
    if (g_cfd < 0) return 1;
    ready_write();
    vlog("waiting for a PC (%d s)", FIRST_CLIENT_S);
    session(NULL);
    ready_remove();
    if (!g_exit) bulk_drain(SEND_STALL_MS);
    bulk_close();
    return 0;
}

/* ---- the network: one session process per connection ------------------------------------- */

static pid_t g_kid[MAX_KIDS];
static int g_kid_busy[MAX_KIDS];

static void on_child(int sig) { (void)sig; }

static int kids_alive(int serving_only) {
    int n = 0;
    for (int i = 0; i < MAX_KIDS; i++) n += g_kid[i] && !(serving_only && g_kid_busy[i]);
    return n;
}

static void reap_kids(void) {
    for (int i = 0; i < MAX_KIDS; i++) {
        if (!g_kid[i]) continue;
        int st;
        pid_t r = waitpid(g_kid[i], &st, WNOHANG);
        if (r == 0) continue;
        if (r > 0 && !g_kid_busy[i])
            vlog("session process %d %s %d", (int)r, WIFEXITED(st) ? "exited with" : "died of signal",
                 WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st));
        g_kid[i] = 0;
    }
}

static void stop_kids(void) {
    for (int i = 0; i < MAX_KIDS; i++) if (g_kid[i]) kill(g_kid[i], SIGTERM);
    for (int t = 0; t < KIDS_STOP_MS / 20 && kids_alive(0); t++) {
        reap_kids();
        if (kids_alive(0)) usleep(20000);
    }
    for (int i = 0; i < MAX_KIDS; i++) {
        if (!g_kid[i]) continue;
        vlog("session process %d does not exit: killed", (int)g_kid[i]);
        kill(g_kid[i], SIGKILL);
        waitpid(g_kid[i], NULL, 0);
        g_kid[i] = 0;
    }
}

static void close_stream(void) {
    shutdown(g_cfd, SHUT_WR);
    uint64_t end = now_us() + 500000u;
    char b[512];
    for (uint64_t t = now_us(); t < end; t = now_us()) {
        struct pollfd pf = { g_cfd, POLLIN, 0 };
        if (poll(&pf, 1, (int)((end - t) / 1000) + 1) <= 0 || recv(g_cfd, b, sizeof b, 0) <= 0) break;
    }
}

static void spawn_client(int fd, int ls, int ud, const sigset_t *unblocked) {
    int slot = -1;
    for (int i = 0; i < MAX_KIDS && slot < 0; i++) if (!g_kid[i]) slot = i;
    if (slot < 0) {
        vlog("too many connections: dropped one");
        close(fd);
        return;
    }
    int busy = kids_alive(1) > 0;
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        vlog("cannot fork a session process: %s", strerror(errno));
        close(fd);
        return;
    }
    if (pid == 0) {
        sigprocmask(SIG_SETMASK, unblocked, NULL);
        signal(SIGCHLD, SIG_DFL);
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(0);
        close(ls);
        if (ud >= 0) close(ud);
        g_cfd = fd;
        g_rx_n = 0;
        g_end[0] = 0;
        atomic_store(&g_stop, g_exit);
        session(busy ? "another PC is already casting: one at a time" : NULL);
        close_stream();
        _exit(0);
    }
    close(fd);
    g_kid[slot] = pid;
    g_kid_busy[slot] = busy;
    vlog("PC connected: session process %d%s", (int)pid, busy ? " (refused: busy)" : "");
}

typedef struct {
    int port;
    int discovery;
    int discovery_port;
} cast_cfg_t;

static int port_or(const char *s, int def) {
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    return !*s || *end || errno || v < 1 || v > 65535 ? def : (int)v;
}

/* $TG_CONFIG_FILE; a missing or malformed value keeps the default */
static void cast_config(cast_cfg_t *c) {
    *c = (cast_cfg_t){ DEFAULT_PORT, 1, DEFAULT_DISCOVERY_PORT };
    char path[300], text[CONFIG_MAX], v[32];
    const char *env = getenv("TG_CONFIG_FILE");
    snprintf(path, sizeof path, "%s", env && *env ? env : TG_PATH_CONFIG "/screencast.conf");
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0) return;
    text[n] = 0;
    if (conf_value(text, "port", v, sizeof v)) c->port = port_or(v, c->port);
    if (conf_value(text, "discovery", v, sizeof v)) c->discovery = strcmp(v, "0") != 0;
    if (conf_value(text, "discovery_port", v, sizeof v)) c->discovery_port = port_or(v, c->discovery_port);
}

static int serve_net(void) {
    char msg[200] = "";
    net_link_t link;
    cast_cfg_t cfg;
    cast_config(&cfg);
    if (net_ask_up(&g_exit, &link, msg, sizeof msg) < 0) {
        if (g_exit) vlog("stopped while the network came up");
        else vlog("the network is not up: %s", msg);
        return g_exit ? 0 : 1;
    }
    vlog("%s %s%s, interface %s, address %s", link.link, link.mode, link.changed ? " (brought up here)" : " (was up)", link.ifname, link.ip);
    int ls = net_listen(cfg.port, msg, sizeof msg);
    if (ls < 0) {
        vlog("%s", msg);
        if (link.changed) net_ask_down();
        return 1;
    }
    int ud = -1;
    if (cfg.discovery && (ud = net_discovery_open(cfg.discovery_port, msg, sizeof msg)) < 0)
        vlog("no discovery: %s", msg);
    ready_write();
    if (ud >= 0) vlog("listening on TCP %d, discovery on UDP %d", cfg.port, cfg.discovery_port);
    else vlog("listening on TCP %d, no discovery", cfg.port);

    sigset_t block, unblocked;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGCHLD);
    struct sigaction ch;
    memset(&ch, 0, sizeof ch);
    ch.sa_handler = on_child;
    sigaction(SIGCHLD, &ch, NULL);
    sigprocmask(SIG_BLOCK, &block, &unblocked);
    uint64_t active = now_us();
    int rc = 0;
    while (!g_exit) {
        reap_kids();
        if (kids_alive(0)) active = now_us();
        else if (now_us() - active >= NET_IDLE_S * 1000000ull) {
            vlog("no PC for %d s: leaving", NET_IDLE_S);
            break;
        }
        struct pollfd pf[2] = { { ls, POLLIN, 0 }, { ud, POLLIN, 0 } };
        struct timespec ts = { 1, 0 };
        int r = ppoll(pf, ud >= 0 ? 2 : 1, &ts, &unblocked);
        if (r < 0 && errno != EINTR) { vlog("poll: %s", strerror(errno)); rc = 1; break; }
        if (r <= 0) continue;
        if (pf[0].revents & (POLLERR | POLLHUP | POLLNVAL)) { vlog("the TCP listener failed"); rc = 1; break; }
        if (ud >= 0 && (pf[1].revents & (POLLERR | POLLHUP | POLLNVAL))) {
            vlog("discovery stopped: the UDP socket failed");
            close(ud);
            ud = -1;
        } else if (ud >= 0 && (pf[1].revents & POLLIN)) {
            net_discovery_handle(ud, cfg.port);
            active = now_us();
        }
        if (pf[0].revents & POLLIN) {
            int fd = net_accept(ls);
            if (fd >= 0) {
                spawn_client(fd, ls, ud, &unblocked);
                active = now_us();
            } else if (errno != EAGAIN && errno != EINTR && errno != ECONNABORTED && errno != EPROTO) {
                vlog("accept: %s", strerror(errno));
                usleep(200000);
            }
        }
    }
    sigprocmask(SIG_SETMASK, &unblocked, NULL);
    signal(SIGCHLD, SIG_DFL);
    vlog("stopping");
    ready_remove();
    if (ud >= 0) close(ud);
    close(ls);
    stop_kids();
    if (link.changed) net_ask_down();
    return rc;
}

int main(int argc, char **argv) {
    int usb = 0, toggle = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "usb")) usb = 1;
        else if (!strcmp(argv[i], "toggle")) toggle = 1;
        else {
            fprintf(stderr, "usage: %s [usb] [toggle] (the PC chooses the source, size and rate in its HELO)\n", argv[0]);
            return 2;
        }
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;         /* no SA_RESTART: blocking calls return */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    int prev = take_over();
    if (toggle && prev) {
        fprintf(stderr, "[screencast] %s\n", prev > 0 ? "stopped the running Screen Cast bridge" : "the running Screen Cast bridge does not exit");
        return prev > 0 ? 0 : 1;
    }
    const char *log = tmp_path("bridge.log");
    char prevlog[300];
    snprintf(prevlog, sizeof prevlog, "%s.1", log);
    rename(log, prevlog);
    g_log = fopen(log, "we");

    if (!usb) g_net = net_wanted();
    pid_write(g_pidfile, sizeof g_pidfile, "bridge.pid");
    if (prev < 0) vlog("the earlier Screen Cast bridge does not exit");
    vlog("mode %s", usb ? "usb (asked)" : g_net ? "network" : "usb (network mode off)");
    int rc;
    if (g_net) {
        g_helo_s = NET_HELO_S;
        rc = serve_net();
    } else {
        rc = serve_usb();
    }
    pid_remove(g_pidfile);
    if (g_log) fclose(g_log);
    /* DJI's client library keeps binder threads that outlive disconnect and touch its statics:
     * leave without running exit handlers */
    if (g_live_used) _exit(rc);
    return rc;
}
