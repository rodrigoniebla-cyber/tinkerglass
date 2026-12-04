// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * wlvdectap: goggles-side bridge that forwards the drone's encoded H.264
 * stream straight from DJI's wireless-link receive channel to a PC over the
 * tinkerglass video USB interface. Pre-decoder, so no DRM is involved and
 * no decode/re-encode happens — we take the same bits the Hantro decoder
 * would have consumed.
 *
 * Wire format mirrors screencast and dronecast (4-byte big-endian length,
 * 4-byte ASCII tag, payload). pixfmt 5 = WL-channel H.264. Owners of the
 * other pixfmts: screencast 1-3, dronecast 4.
 *
 * Writes only $TG_RUN_DIR (default run/wlvdectap). Never /system, never
 * /vendor, never a DJI self-test path.
 */
#ifndef TG_WLVDECTAP_BRIDGE_H
#define TG_WLVDECTAP_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#define WLVDECTAP_PROTO_VERSION 2u
#define WLVDECTAP_PIXFMT_H264_WL 5u
#define WLVDECTAP_MAX_RECORD (16u << 20)

uint64_t now_us(void);
const char *tmp_path(const char *name);
void vlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

int bulk_ready(void);
int bulk_open(void);
void bulk_close(void);
void bulk_log_diagnostics(void);

/* duss_wl_* C API wrapper (dlopened from libOmxWlVdecSource.so). All return
 * 0 on success, negative errno on failure, -ENOSYS if the lib or any
 * required symbol isn't present. */
int wl_open(void);
int wl_close(void);
/* buf is caller-owned; cap is its byte capacity. On success *len is the
 * number of bytes written. Returns -EAGAIN when no data within timeout. */
int wl_recv(uint8_t *buf, size_t cap, size_t *len, int timeout_ms);

#endif
