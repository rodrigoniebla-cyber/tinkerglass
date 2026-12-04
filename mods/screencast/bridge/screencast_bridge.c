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
static int opt_hwenc_probe = 0;     /* --hwenc-probe: dlopen the hw JPEG HAL and exit */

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

/* ---- pipeline (3 slots, 2 worker threads) ------------------------------- *
 *
 *   capture ─► [cap queue] ─► encode ─► [enc queue] ─► send (main thread)
 *
 * We run with three physical slots. Each slot carries its shot_t (reused —
 * screencap_fetch grows the slot's buffer on first use) and a MJPEG output
 * buffer. The slots cycle free → captured → encoded → free as pointers move
 * between three FIFOs guarded by a single mutex and three condvars.
 *
 * Why three threads instead of one? The old serial loop ran
 *   screencap_fetch → mjpeg_encode_bgra → send_frame
 * back-to-back. At 1080p that's ~5 ms shm + ~15 ms encode + ~5 ms USB each
 * frame, serial — a 25 ms ceiling ≈ 40 fps even on a healthy device, and on
 * hardware we only saw 13 fps because stages blocked each other. Splitting
 * them turns the ceiling into the slowest single stage. The encoder is CPU
 * so no amount of pipelining helps past what one core can do; but shm read
 * and USB write run in parallel with encode, which is where the win is. */

#define SC_SLOTS 6
#define SC_ENC_THREADS 3

typedef struct {
    shot_t   shot;
    uint8_t *jpg;
    size_t   jpg_len;
    uint64_t pts_us;
    uint32_t flags;
} sc_slot_t;

static sc_slot_t g_slot[SC_SLOTS];

static pthread_mutex_t g_q_mu     = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_q_cv_free = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  g_q_cv_cap  = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  g_q_cv_enc  = PTHREAD_COND_INITIALIZER;

static int g_q_free[SC_SLOTS], g_q_free_n;
static int g_q_cap [SC_SLOTS], g_q_cap_n;
static int g_q_enc [SC_SLOTS], g_q_enc_n;

/* Per-stage timing accumulators, printed every 5 s. */
static uint64_t g_cap_us, g_cap_n;
static uint64_t g_enc_us, g_enc_n;
static uint64_t g_snd_us, g_snd_n;
static uint64_t g_wait_free_us, g_wait_cap_us, g_wait_enc_us;
static pthread_mutex_t g_stat_mu = PTHREAD_MUTEX_INITIALIZER;
static void stat_add(uint64_t *acc, uint64_t *n, uint64_t v) {
    pthread_mutex_lock(&g_stat_mu);
    *acc += v;
    (*n)++;
    pthread_mutex_unlock(&g_stat_mu);
}

static void q_push(int *q, int *n, int v) { q[(*n)++] = v; }
static int  q_pop (int *q, int *n) {
    int v = q[0];
    for (int i = 1; i < *n; i++) q[i-1] = q[i];
    (*n)--;
    return v;
}

static void q_wake_all(void) {
    pthread_mutex_lock(&g_q_mu);
    pthread_cond_broadcast(&g_q_cv_free);
    pthread_cond_broadcast(&g_q_cv_cap);
    pthread_cond_broadcast(&g_q_cv_enc);
    pthread_mutex_unlock(&g_q_mu);
}

/* Capture thread: pace, screencap_fetch, hand to encode. One producer, so
 * screencap.c's single-threaded globals (the shm socket) stay safe. */
static void *cap_thread(void *_) {
    (void)_;
    const uint64_t period_us = 1000000u / (uint64_t)opt_fps;
    uint64_t next = now_us();
    while (!g_exit) {
        uint64_t t = now_us();
        if (t < next) {
            uint64_t s = next - t;
            if (s > 50000) s = 50000;                             /* responsive to signals */
            struct timespec ts = { 0, (long)(s * 1000) };
            nanosleep(&ts, NULL);
            continue;
        }
        next += period_us;
        if (next < t) next = t + period_us;                       /* fell behind */

        uint64_t wait_t0 = now_us();
        pthread_mutex_lock(&g_q_mu);
        while (!g_exit && g_q_free_n == 0)
            pthread_cond_wait(&g_q_cv_free, &g_q_mu);
        if (g_exit) { pthread_mutex_unlock(&g_q_mu); break; }
        int idx = q_pop(g_q_free, &g_q_free_n);
        pthread_mutex_unlock(&g_q_mu);
        uint64_t wait_dt = now_us() - wait_t0;

        sc_slot_t *s = &g_slot[idx];
        uint64_t t0 = now_us();
        int rc = screencap_fetch(&s->shot, 500);
        uint64_t dt = now_us() - t0;
        if (rc == -EAGAIN) {
            pthread_mutex_lock(&g_q_mu);
            q_push(g_q_free, &g_q_free_n, idx);
            pthread_cond_signal(&g_q_cv_free);
            pthread_mutex_unlock(&g_q_mu);
            continue;
        }
        if (rc < 0) {
            vlog("cap: screencap_fetch=%d; exiting", rc);
            g_exit = 1;
            pthread_mutex_lock(&g_q_mu);
            q_push(g_q_free, &g_q_free_n, idx);
            pthread_mutex_unlock(&g_q_mu);
            break;
        }
        s->pts_us = s->shot.pts_us;
        s->flags  = 1u;                                           /* MJPEG/BGRA: every frame is key */
        pthread_mutex_lock(&g_stat_mu);
        g_cap_us += dt; g_cap_n++;
        g_wait_free_us += wait_dt;
        pthread_mutex_unlock(&g_stat_mu);

        pthread_mutex_lock(&g_q_mu);
        q_push(g_q_cap, &g_q_cap_n, idx);
        pthread_cond_signal(&g_q_cv_cap);
        pthread_mutex_unlock(&g_q_mu);
    }
    q_wake_all();
    return NULL;
}

/* Encode thread: for MJPEG, compress to the slot's jpg buffer; for BGRA, the
 * send side reads shot.bgra directly, so the stage is a pass-through. */
static void *enc_thread(void *_) {
    (void)_;
    while (!g_exit) {
        uint64_t wait_t0 = now_us();
        pthread_mutex_lock(&g_q_mu);
        while (!g_exit && g_q_cap_n == 0)
            pthread_cond_wait(&g_q_cv_cap, &g_q_mu);
        if (g_exit) { pthread_mutex_unlock(&g_q_mu); break; }
        int idx = q_pop(g_q_cap, &g_q_cap_n);
        pthread_mutex_unlock(&g_q_mu);
        uint64_t wait_dt = now_us() - wait_t0;

        sc_slot_t *s = &g_slot[idx];
        int ok = 1;
        uint64_t t0 = now_us();
        if (opt_pixfmt == SCREENCAST_PIXFMT_MJPEG) {
            uint8_t *jpg = NULL; size_t jpg_len = 0;
            if (mjpeg_encode_bgra(s->shot.bgra, s->shot.w, s->shot.h,
                                   &jpg, &jpg_len) < 0) {
                vlog("enc: mjpeg_encode_bgra failed; dropping frame");
                free(jpg);
                ok = 0;
            } else {
                free(s->jpg);                                     /* swap, don't copy */
                s->jpg = jpg;
                s->jpg_len = jpg_len;
            }
        } else {
            s->jpg_len = 0;
        }
        uint64_t dt = now_us() - t0;
        pthread_mutex_lock(&g_stat_mu);
        g_enc_us += dt; g_enc_n++;
        g_wait_cap_us += wait_dt;
        pthread_mutex_unlock(&g_stat_mu);

        pthread_mutex_lock(&g_q_mu);
        if (ok) {
            q_push(g_q_enc, &g_q_enc_n, idx);
            pthread_cond_signal(&g_q_cv_enc);
        } else {
            q_push(g_q_free, &g_q_free_n, idx);
            pthread_cond_signal(&g_q_cv_free);
        }
        pthread_mutex_unlock(&g_q_mu);
    }
    q_wake_all();
    return NULL;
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
        else if (!strcmp(a, "--hwenc-probe")) opt_hwenc_probe = 1;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            fprintf(stderr, "usage: screencast_bridge [--scale 1|2|4] [--fps N] [--pixfmt=bgra|mjpeg] [--quality=N] [--once] [-L] [--hwenc-probe]\n");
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

    /* Prime the pipeline: all slots start on the free queue. */
    for (int i = 0; i < SC_SLOTS; i++) {
        memset(&g_slot[i], 0, sizeof g_slot[i]);
        q_push(g_q_free, &g_q_free_n, i);
    }

    pthread_t cap_tid = 0;
    pthread_t enc_tids[SC_ENC_THREADS] = {0};
    int n_enc = 0;
    if (pthread_create(&cap_tid, NULL, cap_thread, NULL) != 0) {
        vlog("pthread_create cap: %s", strerror(errno));
        return -1;
    }
    for (int i = 0; i < SC_ENC_THREADS; i++) {
        if (pthread_create(&enc_tids[i], NULL, enc_thread, NULL) != 0) {
            vlog("pthread_create enc[%d]: %s", i, strerror(errno));
            if (n_enc == 0) {
                g_exit = 1;
                q_wake_all();
                pthread_join(cap_tid, NULL);
                return -1;
            }
            break;
        }
        n_enc++;
    }
    vlog("pipeline: %d slots, 1 cap + %d enc + 1 send", SC_SLOTS, n_enc);

    uint64_t sent = 0, last_log = now_us();

    /* Send loop: drain PC messages, pop encoded slot, ship it. */
    while (!g_exit) {
        /* Drain any pending PC messages non-blockingly. */
        struct pollfd pfd = { .fd = g_cfd, .events = POLLIN };
        while (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
            if (recv_record(g_cfd, tag, body, sizeof body, &body_len) <= 0) {
                vlog("client gone"); g_exit = 1; goto end_send;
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
                vlog("client QUIT"); g_exit = 1; goto end_send;
            } else {
                vlog("protocol: unexpected %.4s", tag);
            }
            pfd.revents = 0;
        }

        /* Wait up to 5 ms for an encoded slot. Timed so we keep draining PC
         * messages even when nothing's in flight. */
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += 5 * 1000 * 1000;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_nsec -= 1000000000L;
            deadline.tv_sec  += 1;
        }
        int idx = -1;
        uint64_t wait_t0 = now_us();
        pthread_mutex_lock(&g_q_mu);
        while (!g_exit && g_q_enc_n == 0) {
            int wrc = pthread_cond_timedwait(&g_q_cv_enc, &g_q_mu, &deadline);
            if (wrc == ETIMEDOUT) break;
        }
        if (!g_exit && g_q_enc_n > 0) idx = q_pop(g_q_enc, &g_q_enc_n);
        pthread_mutex_unlock(&g_q_mu);
        uint64_t wait_dt = now_us() - wait_t0;
        if (idx < 0) continue;

        sc_slot_t *s = &g_slot[idx];
        uint64_t t0 = now_us();
        int send_rc;
        if (opt_pixfmt == SCREENCAST_PIXFMT_MJPEG) {
            send_rc = send_frame(s->pts_us, s->flags, s->jpg, s->jpg_len);
        } else {
            send_rc = send_frame(s->pts_us, s->flags, s->shot.bgra,
                                  (size_t)s->shot.w * (size_t)s->shot.h * 4u);
        }
        uint64_t dt = now_us() - t0;
        pthread_mutex_lock(&g_stat_mu);
        g_snd_us += dt; g_snd_n++;
        g_wait_enc_us += wait_dt;
        pthread_mutex_unlock(&g_stat_mu);

        pthread_mutex_lock(&g_q_mu);
        q_push(g_q_free, &g_q_free_n, idx);
        pthread_cond_signal(&g_q_cv_free);
        pthread_mutex_unlock(&g_q_mu);

        if (send_rc < 0) { vlog("send_frame: client gone"); g_exit = 1; break; }
        sent++;

        if (now_us() - last_log > 5000000u) {
            pthread_mutex_lock(&g_stat_mu);
            uint64_t cn = g_cap_n, en = g_enc_n, sn = g_snd_n;
            uint64_t ca = g_cap_us, ea = g_enc_us, sa = g_snd_us;
            uint64_t wf = g_wait_free_us, wc = g_wait_cap_us, we = g_wait_enc_us;
            g_cap_n = g_enc_n = g_snd_n = 0;
            g_cap_us = g_enc_us = g_snd_us = 0;
            g_wait_free_us = g_wait_cap_us = g_wait_enc_us = 0;
            pthread_mutex_unlock(&g_stat_mu);
            vlog("cast: %llu frames in last 5s | cap=%.1fms(wait_free=%.1fms) enc=%.1fms(wait_cap=%.1fms) snd=%.1fms(wait_enc=%.1fms)",
                 (unsigned long long)sent,
                 cn ? ca / 1000.0 / cn : 0.0, cn ? wf / 1000.0 / cn : 0.0,
                 en ? ea / 1000.0 / en : 0.0, en ? wc / 1000.0 / en : 0.0,
                 sn ? sa / 1000.0 / sn : 0.0, sn ? we / 1000.0 / sn : 0.0);
            sent = 0;
            last_log = now_us();
        }
    }
end_send:
    g_exit = 1;
    q_wake_all();
    if (cap_tid) pthread_join(cap_tid, NULL);
    for (int i = 0; i < n_enc; i++) pthread_join(enc_tids[i], NULL);

    for (int i = 0; i < SC_SLOTS; i++) {
        free(g_slot[i].shot.bgra);
        g_slot[i].shot.bgra = NULL;
        g_slot[i].shot.cap  = 0;
        free(g_slot[i].jpg);
        g_slot[i].jpg = NULL;
        g_slot[i].jpg_len = 0;
    }
    screencap_free(&shot);                                        /* closes shm socket */
    return 0;
}

int main(int argc, char **argv) {
    install_signals();
    if (parse_args(argc, argv) < 0) return 2;

    /* Log file alongside pcdisplay's convention. */
    mkdir(tmp_path(""), 0755);                                     /* best-effort */
    g_log = fopen(tmp_path("bridge.log"), "w");

    if (opt_hwenc_probe) {
        int rc = hwenc_probe();
        if (g_log) fclose(g_log);
        return rc < 0 ? 3 : 0;
    }

    int rc = session();
    bulk_close();
    if (g_log) fclose(g_log);
    return rc;
}
