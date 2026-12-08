/*
 * analog_view — put the analog FPV picture on the goggles' screen.
 *
 * The daemon (s2_sdr_daemon) renders the live RF spectrum / waterfall /
 * FM-CVBS video into a shared file, /data/local/tmp/odji/sdr-canvas.bin
 * (64-byte "OSDR" header + 640x360 ARGB). A worker thread in dji_glasses
 * reads that file and blits it, 2x centred, straight into the 1920x1080
 * pixel surfaces the UI renders: the ones found in /proc/self/maps as
 * exactly 1920*1080*4 rw dmabuf/ion/gralloc mappings.
 *
 * Why not the push_frame interposition: core.display already hooks
 * duss_hal_display_push_frame, and its third argument is a frame *descriptor*
 * (plane pointers/geometry), not the pixels. Writing a picture means writing
 * into the mapped surface the descriptor points at. This mirrors OpenDJI's
 * proven mod_sdr_view (MIT), re-implemented on the tinkerglass mod ABI and
 * with its safety checks.
 *
 * Safety:
 *  - Only writes into mappings that are rw AND exactly 1920x1080x4: anything
 *    else is never touched.
 *  - Only blits when a valid OSDR canvas exists and its mode is 1 (analog) or
 *    2 (scan); in mode 0 (digital) it does nothing.
 *  - Never blocks the UI thread: the work runs on our own thread, polling at
 *    20 Hz, and skips frames until the canvas sequence number changes.
 *  - Honors /data/local/tmp/odji/sdr-view-off as a kill switch.
 *  - A power-cycle, or unloading the mod, leaves everything as it was.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * (Surface discovery + 2x blit follow OpenDJI mod_display_hook / mod_sdr_view, MIT.)
 */
#define _GNU_SOURCE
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
#define MAX_SURF 8

/* Mirrors struct sdr_canvas_hdr in s2_sdr_daemon.c: nine u32 fields, then
 * reserved[7] — 64 bytes before the pixels. */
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

static const tg_host *H;
static volatile int g_run;
static pthread_t g_thread;

static void vlog(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (H) {
        char buf[256];
        vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        H->log(TG_INFO, H->mod_id, "%s", buf);
        return;
    }
    va_end(ap);
    FILE *f = fopen(LOG_PATH, "a");
    if (!f) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static int file_exists(const char *p) { struct stat s; return stat(p, &s) == 0; }

/* Read the OSDR canvas atomically (the daemon writes a .tmp then renames). */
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
    if (got < sizeof g_canvas) return -1;
    return 0;
}

/* Find the 1920x1080x4 rw surfaces in this process: exactly the mapping size,
 * and a dmabuf/ion/gralloc backing. Nothing else is ever a candidate. */
static int find_surfaces(uint32_t **out, int max) {
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    int n = 0;
    char line[512];
    while (n < max && fgets(line, sizeof line, f)) {
        if (!strstr(line, "dmabuf") && !strstr(line, "ion") && !strstr(line, "gralloc")) continue;
        unsigned long lo = 0, hi = 0;
        char perms[8] = {0};
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w') continue;
        if ((size_t)(hi - lo) != FRAME_BYTES) continue;
        out[n++] = (uint32_t *)(uintptr_t)lo;
    }
    fclose(f);
    return n;
}

/* 2x centred blit 640x360 -> 1280x720 at (320,180) inside 1920x1080 ARGB,
 * with a thin accent border. */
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
    for (int y = oy; y < oy + (int)CANVAS_H * 2; y++) {
        dst[(size_t)y * FRAME_W + (ox - 2)] = border;
        dst[(size_t)y * FRAME_W + (ox - 1)] = border;
        dst[(size_t)y * FRAME_W + (ox + CANVAS_W * 2)] = border;
        dst[(size_t)y * FRAME_W + (ox + CANVAS_W * 2 + 1)] = border;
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

static void *worker_main(void *arg) {
    (void)arg;
    uint32_t *surfs[MAX_SURF];
    int nsurf = 0, tick = 0;
    uint32_t last_seq = 0;
    sleep(3);                     /* let dji_glasses and core.display settle */
    nsurf = find_surfaces(surfs, MAX_SURF);
    vlog("online: %d surface(s)", nsurf);

    while (g_run) {
        if (file_exists(OFF_FLAG)) { usleep(100000); continue; }
        if (nsurf == 0 && (++tick % 20) == 0) nsurf = find_surfaces(surfs, MAX_SURF);
        if (nsurf > 0 && read_canvas() == 0) {
            if ((g_canvas.hdr.mode == 1u || g_canvas.hdr.mode == 2u) &&
                g_canvas.hdr.seq != last_seq) {
                last_seq = g_canvas.hdr.seq;
                for (int i = 0; i < nsurf; i++) blit_2x(surfs[i], g_canvas.px);
            }
        }
        usleep(50000);            /* 20 Hz */
    }
    return NULL;
}

__attribute__((visibility("default")))
int tg_mod_init(const tg_host *host) {
    H = host;
    mkdir("/data/local/tmp/odji", 0777);
    g_run = 1;
    if (pthread_create(&g_thread, NULL, worker_main, NULL) != 0) {
        g_run = 0;
        vlog("no worker thread");
        return -1;
    }
    vlog("init");
    return 0;
}
