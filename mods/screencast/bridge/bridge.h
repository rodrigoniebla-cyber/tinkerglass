// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * screencast — tinkerglass bridge that streams the goggles' GUI plane to a PC
 * over the tinkerglass video USB interface (same endpoints pcdisplay uses, but
 * reversed: goggles produce frames, PC consumes them). The wire format is a
 * small custom protocol instead of protobuf; see wire format below. A later
 * version will add hardware H.264 encoding via /dev/codec-h264e; today the
 * payload is raw BGRA from core.display's existing screencap path.
 *
 * Writes only $TG_RUN_DIR (default run/screencast). Never touches /system,
 * /vendor, or any DJI self-test path.
 */
#ifndef TG_SCREENCAST_BRIDGE_H
#define TG_SCREENCAST_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

/* ---- wire format --------------------------------------------------------- */
/*
 * Each record is a 4-byte big-endian length prefix followed by a payload of
 * that length. The payload begins with a 4-byte ASCII tag that names the
 * message type. Receivers must reject a zero-length, oversized, truncated or
 * malformed record. The bridge limits a record to 16 MiB.
 *
 * PC  -> goggles tags:
 *   "HELO"  [u32 version_be][u32 want_pixfmt_be]
 *   "PING"  [u64 pc_us_be]
 *   "QUIT"  (empty)
 *
 * goggles -> PC tags:
 *   "INFO"  [u32 w][u32 h][u32 fps_num][u32 fps_den][u32 pixfmt][u32 version]
 *             pixfmt: 1 = BGRA (row-major, straight alpha from the GUI plane),
 *                     2 = H264 Annex-B (future — hardware encode via lib_vc_encoder.so),
 *                     3 = MJPEG (JFIF-framed JPEG per frame, libjpeg-turbo).
 *   "FRAM"  [u64 pts_us_be][u32 flags_be][ frame bytes ... ]
 *             flags bit 0: keyframe (always set for BGRA/MJPEG; set at IDR for H264).
 *   "PONG"  [u64 pc_us_be][u64 device_us_be]
 *   "DONE"  ASCII reason (no trailing NUL).
 */
#define SCREENCAST_PROTO_VERSION 2u
#define SCREENCAST_PIXFMT_BGRA   1u
#define SCREENCAST_PIXFMT_H264   2u
#define SCREENCAST_PIXFMT_MJPEG  3u
#define SCREENCAST_MAX_RECORD    (16u << 20)
#define SCREENCAST_LENGTH_PREFIX 4

/* ---- time / paths / log -------------------------------------------------- */
uint64_t now_us(void);
/* $TG_RUN_DIR/<name>, default tinkerglass's run/screencast */
const char *tmp_path(const char *name);
void vlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* ---- usb_bulk.c ---------------------------------------------------------- */
int  bulk_ready(void);
int  bulk_open(void);
void bulk_close(void);
void bulk_log_diagnostics(void);

/* ---- screencap.c --------------------------------------------------------- */
typedef struct {
    int w, h;              /* pixels, after scaling */
    int scale;             /* 1, 2 or 4; 1920x1080 / scale                   */
    uint8_t *bgra;         /* w*h*4 bytes, row-major, straight alpha         */
    size_t   cap;          /* allocation size                                */
    uint64_t pts_us;       /* capture timestamp, monotonic                   */
} shot_t;

int  screencap_init(int scale);
int  screencap_fetch(shot_t *out, int timeout_ms);  /* 0 ok, <0 error */
void screencap_free(shot_t *s);

/* ---- mjpeg.c ------------------------------------------------------------- */
/* libjpeg-turbo on /system/lib64/libjpeg.so. Opens on first use. All failures
 * reported through vlog; returns <0 if unavailable or encoding fails. */
int    mjpeg_available(void);                    /* 1 if libjpeg was loadable */
int    mjpeg_init(int quality);                  /* 0 ok; sets global quality 1..100 */
/* Encode `in` (BGRA, w*h*4) into a JPEG byte stream. `*out` is a malloc'd
 * buffer owned by the caller; `*out_len` holds its size. Returns 0 on
 * success, <0 on failure. */
int    mjpeg_encode_bgra(const uint8_t *bgra, int w, int h,
                         uint8_t **out, size_t *out_len);
void   mjpeg_shutdown(void);

/* ---- hwenc.c (hardware JPEG probe; not wired to the pipeline yet) -------- */
int    hwenc_probe(void);

#endif
