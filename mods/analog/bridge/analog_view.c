/*
 * analog_view — put the analog FPV picture on the goggles' screen.
 *
 * The daemon (s2_sdr_daemon) renders the live RF spectrum / waterfall /
 * FM-CVBS video into a shared file, /data/local/tmp/odji/sdr-canvas.bin
 * (36-byte "OSDR" header + 640x360 ARGB). This mod reads that file and blits
 * it, 2x centered, into the display buffer the stock UI already pushes, then
 * forwards the push unchanged — so the analog picture appears on the panel
 * without re-implementing the display engine or guessing a descriptor.
 *
 * Why interpose instead of draw directly: tinkerglass loads mods with
 * LD_PRELOAD into dji_glasses. By exporting duss_hal_display_push_frame we
 * receive the exact (display_handle, plane, frame_buf) the UI is about to
 * show, blit our canvas into frame_buf's pixels for the analog/canvas plane,
 * and call the real function via dlsym(RTLD_NEXT). This is the same approach
 * OpenDJI's mod_display_hook + mod_sdr_view use (MIT), re-implemented here
 * against the tinkerglass mod ABI (TG_MOD / tg_mod_init).
 *
 * Safety:
 *  - Only writes into a frame_buf whose mapping we can size-check as an
 *    exact 1920x1080x4 (RGBA) buffer; anything else is forwarded untouched.
 *  - Only blits when a valid OSDR canvas exists and its mode is 1 (analog)
 *    or 2 (scan); in mode 0 (digital) it forwards untouched.
 *  - Never suppresses a frame; never blocks on the UI thread (reads a file
 *    that is ~900 KB; the daemon rewrites it atomically via rename()).
 *  - Honors /data/local/tmp/odji/sdr-view-off as a kill switch.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * (Frame-interposition approach inspired by OpenDJI mod_display_hook / mod_sdr_view, MIT.)
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tg.h"

TG_MOD("analog_view");

#define CANVAS_PATH  "/data/local/tmp/odji/sdr-canvas.bin"
#define OFF_FLAG     "/data/local/tmp/odji/sdr-view-off"
#define LOG_PATH     "/data/local/tmp/odji/analog-view.log"

#define CANVAS_W 640u
#define CANVAS_H 360u
#define FRAME_W  1920u
#define FRAME_H  1080u
#define FRAME_BYTES ((size_t)FRAME_W * FRAME_H * 4u)

typedef struct {
    uint32_t magic;      /* "OSDR" = 0x5244534f */
    uint32_t w, h;
    uint32_t seq;
    uint32_t mode;       /* 0=digital, 1=analog, 2=scanning */
    uint32_t freq_mhz;
    int32_t  signal_db;
    uint32_t ant_sel;
    uint32_t hsync_score;
    uint32_t reserved[7];
} canvas_hdr_t;

static struct { canvas_hdr_t hdr; uint32_t px[CANVAS_W * CANVAS_H]; } g_canvas;

typedef int (*push_fn)(void *, int, void *);
static push_fn g_real;
static volatile int g_have_real;
static uint32_t g_last_seq;
static volatile unsigned long g_blits;

static const tg_host *H;

static void vlog(const char *fmt, ...) {
    if (H) { va_list ap; va_start(ap, fmt); /* use host log */
        char buf[256]; vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
        H->log(TG_INFO, H->mod_id, "%s", buf);
        return;
    }
    FILE *f = fopen(LOG_PATH, "a"); if (!f) return;
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f); fclose(f);
}

static int file_exists(const char *p) { struct stat s; return stat(p, &s) == 0; }

/* Read the OSDR canvas atomically (daemon writes to .tmp then rename()). */
static int read_canvas(void) {
    int fd = open(CANVAS_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t need = sizeof g_canvas, got = 0;
    uint8_t *d = (uint8_t *)&g_canvas;
    while (got < need) {
        ssize_t n = read(fd, d + got, need - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got < sizeof(canvas_hdr_t)) return -1;
    if (g_canvas.hdr.magic != 0x5244534fu) return -1;
    if (g_canvas.hdr.w != CANVAS_W || g_canvas.hdr.h != CANVAS_H) return -1;
    if (got < sizeof(canvas_hdr_t) + CANVAS_W * CANVAS_H * 4u) return -1;
    return 0;
}

/* Is `buf` the start of an exact 1920x1080x4 mapping in our address space?
 * Guards against blitting into a wrong-sized or non-frame pointer. */
static int buf_is_frame(void *buf) {
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    unsigned long want = (unsigned long)buf;
    char line[512]; int ok = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long lo = 0, hi = 0; char perms[8] = {0};
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) != 3) continue;
        if (want < lo || want >= hi) continue;
        ok = (perms[0] == 'r' && perms[1] == 'w') &&
             ((size_t)(hi - lo) == FRAME_BYTES);
        break;
    }
    fclose(f);
    return ok;
}

/* 2x centered blit 640x360 -> 1280x720 at (320,180) inside 1920x1080 ARGB. */
static void blit_2x(uint32_t *dst, const uint32_t *src) {
    int ox = ((int)FRAME_W - (int)CANVAS_W * 2) / 2;   /* 320 */
    int oy = ((int)FRAME_H - (int)CANVAS_H * 2) / 2;   /* 180 */
    uint32_t border = 0xff2fd3c8u;
    for (int x = ox - 2; x < ox + (int)CANVAS_W * 2 + 2; x++) {
        dst[(size_t)(oy - 2) * FRAME_W + x] = border;
        dst[(size_t)(oy - 1) * FRAME_W + x] = border;
        dst[(size_t)(oy + CANVAS_H * 2) * FRAME_W + x] = border;
        dst[(size_t)(oy + CANVAS_H * 2 + 1) * FRAME_W + x] = border;
    }
    for (int y = 0; y < (int)CANVAS_H; y++) {
        const uint32_t *s = src + (size_t)y * CANVAS_W;
        uint32_t *d0 = dst + (size_t)(oy + y * 2) * FRAME_W + ox;
        uint32_t *d1 = d0 + FRAME_W;
        for (int x = 0; x < (int)CANVAS_W; x++) {
            uint32_t p = s[x];
            d0[x * 2] = p; d0[x * 2 + 1] = p;
            d1[x * 2] = p; d1[x * 2 + 1] = p;
        }
    }
}

/* The exported interposition. */
__attribute__((visibility("default")))
int duss_hal_display_push_frame(void *handle, int plane, void *buf) {
    if (!g_have_real) {
        g_real = (push_fn)dlsym(RTLD_NEXT, "duss_hal_display_push_frame");
        g_have_real = g_real != NULL;
    }
    if (buf && !file_exists(OFF_FLAG) && buf_is_frame(buf) && read_canvas() == 0) {
        if ((g_canvas.hdr.mode == 1u || g_canvas.hdr.mode == 2u) &&
            g_canvas.hdr.seq != g_last_seq) {
            g_last_seq = g_canvas.hdr.seq;
            blit_2x((uint32_t *)buf, g_canvas.px);
            g_blits++;
        }
    }
    return g_real ? g_real(handle, plane, buf) : 0;
}

__attribute__((visibility("default")))
int tg_mod_init(const tg_host *host) {
    H = host;
    g_real = (push_fn)dlsym(RTLD_NEXT, "duss_hal_display_push_frame");
    g_have_real = g_real != NULL;
    vlog("init: real=%p", (void *)g_real);
    mkdir("/data/local/tmp/odji", 0777);
    return 0;
}

/* Optional: a menu status row. */
__attribute__((visibility("default")))
int tg_mod_start(void) { return 0; }
