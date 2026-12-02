// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * screencap.c — fetch GUI-plane screenshots from core.display.
 *
 * core.display's worker thread watches TG_PATH_RUN "/display/screencap.req".
 * We write a scale (1, 2, or 4) into that file; it answers with the GUI plane
 * as BGRA in TG_PATH_RUN "/display/screencap.bgra". The worker polls every
 * 20 ms, so request-to-reply latency is bounded by a few polls. On failure
 * the module writes screencap.bgra.err with a reason. See
 * device/core/display/display.c and host/core/src/screen.ts.
 *
 * This file reads BGRA back as a byte stream; no DJI library is loaded.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bridge.h"
#include "tg_contract.h"

#define REQ_FILE  TG_PATH_RUN "/display/screencap.req"
#define CAP_FILE  TG_PATH_RUN "/display/screencap.bgra"
#define CAP_ERR   TG_PATH_RUN "/display/screencap.bgra.err"

static int g_scale = 2;
static int g_w = TG_SCREEN_W / 2;
static int g_h = TG_SCREEN_H / 2;

static int write_scale_file(int scale) {
    int fd = open(REQ_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    char d[4];
    int n = snprintf(d, sizeof d, "%d\n", scale);
    int rc = write(fd, d, (size_t)n) == n ? 0 : -1;
    close(fd);
    return rc;
}

static int read_all(int fd, uint8_t *buf, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t r = read(fd, buf + off, n - off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    return 0;
}

int screencap_init(int scale) {
    if (scale != 1 && scale != 2 && scale != 4) {
        vlog("screencap: scale %d not in {1,2,4}; using 2", scale);
        scale = 2;
    }
    g_scale = scale;
    g_w = TG_SCREEN_W / scale;
    g_h = TG_SCREEN_H / scale;
    /* Prime: drop any stale reply or error from an earlier session. */
    unlink(CAP_FILE);
    unlink(CAP_ERR);
    unlink(REQ_FILE);
    vlog("screencap: %dx%d (scale=%d)", g_w, g_h, scale);
    return 0;
}

int screencap_fetch(shot_t *out, int timeout_ms) {
    size_t need = (size_t)g_w * (size_t)g_h * 4u;
    if (out->cap < need) {
        uint8_t *p = realloc(out->bgra, need);
        if (!p) return -ENOMEM;
        out->bgra = p;
        out->cap = need;
    }
    out->w = g_w;
    out->h = g_h;
    out->scale = g_scale;

    /* Ask for a frame. Don't clobber a reply that is already here. */
    if (access(CAP_FILE, F_OK) != 0 && access(CAP_ERR, F_OK) != 0) {
        if (write_scale_file(g_scale) < 0) {
            vlog("screencap: cannot write %s: %s", REQ_FILE, strerror(errno));
            return -errno;
        }
    }

    /* Tight 2 ms poll: core.display's worker wakes every 20 ms, so this just
     * makes sure we don't add our own extra round of 10 ms sleep on top. */
    struct timespec sleep_ts = { 0, 2 * 1000 * 1000 };
    uint64_t deadline = now_us() + (uint64_t)timeout_ms * 1000u;
    for (;;) {
        struct stat st;
        if (stat(CAP_FILE, &st) == 0 && (size_t)st.st_size == need) break;
        if (access(CAP_ERR, F_OK) == 0) {
            char reason[256] = "";
            int fd = open(CAP_ERR, O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                ssize_t n = read(fd, reason, sizeof reason - 1);
                if (n > 0) reason[n] = 0;
                close(fd);
            }
            unlink(CAP_ERR);
            vlog("screencap: refused: %s", reason);
            /* Retry on the next call. */
            return -EAGAIN;
        }
        if (now_us() > deadline) {
            vlog("screencap: no reply within %d ms (session running?)", timeout_ms);
            return -ETIMEDOUT;
        }
        nanosleep(&sleep_ts, NULL);
    }

    int fd = open(CAP_FILE, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { vlog("screencap: open %s: %s", CAP_FILE, strerror(errno)); return -errno; }
    int rc = read_all(fd, out->bgra, need);
    close(fd);
    unlink(CAP_FILE);
    if (rc < 0) { vlog("screencap: short read of %s", CAP_FILE); return -EIO; }
    out->pts_us = now_us();

    /* Pipeline: start producing the next frame on the goggles side while the
     * caller is busy pushing this one over USB. Fire-and-forget; errors are
     * caught on the next fetch (CAP_ERR branch above). */
    (void)write_scale_file(g_scale);
    return 0;
}

void screencap_free(shot_t *s) {
    free(s->bgra);
    s->bgra = NULL;
    s->cap = 0;
}
