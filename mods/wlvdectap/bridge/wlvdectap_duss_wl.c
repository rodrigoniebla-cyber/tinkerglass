// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * wlvdectap_duss_wl: dlopen wrapper around libOmxWlVdecSource.so's
 * duss_wl_* C API. Confirmed exports on firmware 01.00.1600:
 *   duss_wl_create_channel, duss_wl_destroy_channel,
 *   duss_wl_channel_create_codec, duss_wl_channel_destroy_codec,
 *   duss_wl_set_parm, duss_wl_recv, duss_wl_recv_on, duss_wl_recv_off,
 *   duss_log_control, duss_osal_get_boot_time.
 *
 * What we do not know yet and must settle on hardware:
 *   1. The signatures of each function (arg counts/types). The names alone
 *      don't tell us. Best route: strace dji_media_server during a
 *      LiveView start and read the arguments off the regs, or extract them
 *      from `libwlm_liveview.so` call sites.
 *   2. The channel's data_type, tunnel_id, and codec parameters. Strings
 *      in libOmxWlSink.so hint at `wlm_data_type`, `wlm_sink_type`,
 *      `wlm_tunnel_id` as the field names. Values live in media_server's
 *      runtime state.
 *   3. Whether the channel is single-subscriber. If opening a second
 *      channel on the same data_type returns -EBUSY, we need a tee or to
 *      take over media_server's channel (which starves the display).
 *
 * The library stays dlopened for the mod's lifetime: WL channels own
 * kernel DMA descriptors and unmapping the lib under a live channel is
 * unsafe.
 *
 * See docs/liveview-tap.md, section "Option B — wlvdectap scaffold".
 */
#include <dlfcn.h>
#include <errno.h>
#include <string.h>
#include <sys/time.h>

#include "bridge.h"

/* These signatures are GUESSES to make the bridge compile. Rewrite after
 * strace on hardware. Typical duss_* signatures use int for status codes
 * and pointer-to-handle out-params. */
typedef int (*wl_create_channel_t)(void **out_channel);
typedef int (*wl_destroy_channel_t)(void *channel);
typedef int (*wl_channel_create_codec_t)(void *channel, int codec_type);
typedef int (*wl_channel_destroy_codec_t)(void *channel);
typedef int (*wl_set_parm_t)(void *channel, int parm_id, const void *value, int value_len);
typedef int (*wl_recv_on_t)(void *channel);
typedef int (*wl_recv_off_t)(void *channel);
typedef int (*wl_recv_t)(void *channel, void *buf, int cap, int *out_len, int timeout_ms);

static void *g_lib;
static void *g_channel;
static wl_create_channel_t        g_create_channel;
static wl_destroy_channel_t       g_destroy_channel;
static wl_channel_create_codec_t  g_create_codec;
static wl_channel_destroy_codec_t g_destroy_codec;
static wl_set_parm_t              g_set_parm;
static wl_recv_on_t               g_recv_on;
static wl_recv_off_t              g_recv_off;
static wl_recv_t                  g_recv;

static void *sym(const char *name) {
    void *p = dlsym(g_lib, name);
    if (!p) vlog("wlvdectap: dlsym(%s): %s", name, dlerror() ? dlerror() : "(null)");
    return p;
}

static int load_lib(void) {
    if (g_lib) return 0;
    g_lib = dlopen("libOmxWlVdecSource.so", RTLD_NOW | RTLD_GLOBAL);
    if (!g_lib) {
        vlog("wlvdectap: dlopen libOmxWlVdecSource.so: %s", dlerror());
        return -ENOSYS;
    }
    g_create_channel  = (wl_create_channel_t)sym("duss_wl_create_channel");
    g_destroy_channel = (wl_destroy_channel_t)sym("duss_wl_destroy_channel");
    g_create_codec    = (wl_channel_create_codec_t)sym("duss_wl_channel_create_codec");
    g_destroy_codec   = (wl_channel_destroy_codec_t)sym("duss_wl_channel_destroy_codec");
    g_set_parm        = (wl_set_parm_t)sym("duss_wl_set_parm");
    g_recv_on         = (wl_recv_on_t)sym("duss_wl_recv_on");
    g_recv_off        = (wl_recv_off_t)sym("duss_wl_recv_off");
    g_recv            = (wl_recv_t)sym("duss_wl_recv");
    if (!g_create_channel || !g_recv || !g_recv_on || !g_set_parm) {
        vlog("wlvdectap: required symbols missing");
        return -ENOSYS;
    }
    return 0;
}

int wl_open(void) {
    int rc = load_lib();
    if (rc < 0) return rc;

    rc = g_create_channel(&g_channel);
    if (rc != 0 || !g_channel) {
        vlog("wlvdectap: create_channel=%d channel=%p", rc, g_channel);
        return rc ? rc : -EIO;
    }

    /* Placeholder codec type; real value TBD on hardware. H.264 == 1 in
     * most OMX IL mappings, but DJI's enum may differ. */
    const int H264_PLACEHOLDER = 1;
    if (g_create_codec) {
        rc = g_create_codec(g_channel, H264_PLACEHOLDER);
        if (rc != 0) vlog("wlvdectap: create_codec=%d (continuing)", rc);
    }

    /* set_parm calls with the wlm_data_type / wlm_tunnel_id values go here
     * once extracted. Skip them for now; recv_on will fail if required. */

    rc = g_recv_on(g_channel);
    if (rc != 0) {
        vlog("wlvdectap: recv_on=%d", rc);
        wl_close();
        return rc;
    }
    return 0;
}

int wl_close(void) {
    if (!g_channel) return 0;
    if (g_recv_off)         g_recv_off(g_channel);
    if (g_destroy_codec)    g_destroy_codec(g_channel);
    if (g_destroy_channel)  g_destroy_channel(g_channel);
    g_channel = NULL;
    return 0;
}

int wl_recv(uint8_t *buf, size_t cap, size_t *len, int timeout_ms) {
    if (!g_channel || !g_recv) return -ENOSYS;
    int out = 0;
    int rc = g_recv(g_channel, buf, (int)cap, &out, timeout_ms);
    if (rc != 0) return rc;
    if (out <= 0) return -EAGAIN;
    *len = (size_t)out;
    return 0;
}
