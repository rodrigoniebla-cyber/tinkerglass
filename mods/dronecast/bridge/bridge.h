// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * dronecast: goggles-side bridge that forwards DJI LiveView H.264 datagrams
 * from /tmp/liveview_to_wifi to a PC over the tinkerglass video USB interface.
 * Wire format mirrors screencast (bridge.h): 4-byte big-endian length prefix,
 * then a 4-byte ASCII tag, then the payload. pixfmt 4 = H.264 liveview;
 * screencast owns 1-3.
 *
 * Writes only $TG_RUN_DIR (default run/dronecast). Never touches /system,
 * /vendor, or any DJI self-test path.
 */
#ifndef TG_DRONECAST_BRIDGE_H
#define TG_DRONECAST_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#define DRONECAST_PROTO_VERSION 2u
#define DRONECAST_PIXFMT_H264_LIVEVIEW 4u
#define DRONECAST_MAX_RECORD (16u << 20)
#define DRONECAST_LENGTH_PREFIX 4

uint64_t now_us(void);
const char *tmp_path(const char *name);
void vlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

int bulk_ready(void);
int bulk_open(void);
void bulk_close(void);
void bulk_log_diagnostics(void);

#endif
