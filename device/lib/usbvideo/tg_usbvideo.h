/*
 * tg_usbvideo.h — tinkerglass' USB video interface for a program that streams over it (PC
 * Display's and Screen Cast's bridges): the FunctionFS endpoints as one byte stream.
 *
 * One program at a time: bulk_open takes run/video.lock (TG_FILE_VIDEO_LOCK) before it opens
 * the endpoints and names itself in it; bulk_close (or the program's end) lets go. A second
 * program gets EBUSY and the holder's "<name> (pid <pid>)", so it can say who has the interface.
 * The program provides vlog().
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef TG_USBVIDEO_H
#define TG_USBVIDEO_H

#include <stddef.h>

/* the endpoint files exist (the USB mode is up) */
int  bulk_ready(void);
/* Take the interface for `who` (a mod id), start the pumps; the fd to serve, or -1. errno
 * EBUSY: another program has it; `holder` (when given) gets its "<name> (pid <pid>)", or "" when
 * it has not written it yet. Idempotent while open. */
int  bulk_open(const char *who, char *holder, size_t holder_n);
/* Wait, for at most `ms`, until what the program wrote to the fd has gone out on the endpoint
 * (or the pumps stopped); 0 when it has, -1 when not. Call before bulk_close, which drops the rest. */
int  bulk_drain(int ms);
/* end the session: stop the pumps, close the endpoints, give the interface back */
void bulk_close(void);
void bulk_log_diagnostics(void);

void vlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
