// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * wlvdectap_duss_wl: dlopen wrapper around the `duss_wl_*` C API DJI
 * ships for pre-decoder wireless-link receive.
 *
 * Defining library (confirmed 2026-12-03 by static analysis of a pulled
 * copy of the goggles' /system/lib64):
 *   /system/lib64/libduml_frwk.so
 *
 * libOmxWlVdecSource.so IMPORTS these symbols; libduml_frwk.so EXPORTS
 * them; libwl_codec.so / libwlm.so are the implementations the exported
 * entries dispatch into.
 *
 * Signatures derived from `duss_wl_create_channel` / `_set_parm` /
 * `_recv` / `_recv_on` / `_recv_off` disassembly in libduml_frwk.so and
 * from `dji::WlVdecSource::init` in libOmxWlVdecSource.so (which calls
 * all of them). The decisive clues were:
 *   - `duss_wl_create_channel`: memcpy's 0xaa0 (2720) bytes from arg1
 *     into a freshly-malloc'd 0xb08 (2824) byte channel, then writes
 *     the pointer through arg2. So arg1 is the config struct (2720 B)
 *     and arg2 is `duss_wl_channel_t **`.
 *   - `duss_wl_recv`: tail-calls a vtable entry at [channel->+0x40]+0x10
 *     with x1 passed through and x2 (an int) interpreted as milliseconds
 *     (the fallback path multiplies it by 1000 and calls usleep). So the
 *     public signature is (channel*, frm_out*, int timeout_ms).
 *   - `duss_wl_set_parm`: tail-calls [channel->+0x40]+0x18 with a hard-
 *     coded size of 0xa8 (168) in x2. So the parm struct is 168 bytes
 *     and the public API takes (channel*, parm*). The caller in
 *     WlVdecSource::init builds an 0x90-ish stack buffer, stashes
 *     per-port bytes into it, then calls set_parm with &buf.
 *
 * Config surface:
 *   The 2720-byte duss_wl_channel_cfg_t struct is almost certainly built
 *   from on-device JSON: /system/etc/wlm_cfg.json (27 KB) is the wlm
 *   module config and libduml_frwk exports a family of json_to_duss_wl_*
 *   parsers. /system/etc/latency_first_lvpipe.json carries the
 *   low-latency liveview pipe parameters. On first hardware pass, probe
 *   libduml_frwk.so for a `duss_wl_cfg_load_from_json` or similar entry
 *   and route the config through it rather than trying to hand-build
 *   2720 bytes.
 *
 * Until then this file keeps a zeroed config stub — the first on-device
 * launch of wlvdectap will fail at create_channel with an error we can
 * read (`[tinkerglass] wlvdectap: create_channel=<rc>`), and that
 * failure is the first-hardware action item.
 *
 * The library stays dlopened for the mod's lifetime: WL channels own
 * kernel DMA descriptors and unmapping the lib under a live channel is
 * unsafe.
 *
 * See docs/liveview-tap.md, section "Option B — pre-decoder tap via
 * `duss_wl_recv`".
 */
#include <dlfcn.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>

#include "bridge.h"

/* Sizes come from the disassembly, not from DJI headers. */
#define DUSS_WL_CHANNEL_CFG_SIZE 2720   /* 0xaa0: memcpy length in create_channel */
#define DUSS_WL_PARM_SIZE        168    /* 0xa8:  hardcoded size in set_parm */

/* Opaque types; the mod never pokes into their fields. duss_wl_frame_t
 * is sized up to 64 KB so stack allocation stays safe — the disassembly
 * (duss_wl_recv's fallback writes zero at +41952 inside the struct) says
 * the real thing is at least ~42 KB. */
#define DUSS_WL_FRAME_SIZE_HINT (64u * 1024u)
typedef struct duss_wl_channel_cfg_s { uint8_t raw[DUSS_WL_CHANNEL_CFG_SIZE]; } duss_wl_channel_cfg_t;
typedef struct duss_wl_channel_s      duss_wl_channel_t;
typedef struct duss_wl_frame_s        { uint8_t raw[DUSS_WL_FRAME_SIZE_HINT]; } duss_wl_frame_t;
typedef struct duss_wl_codec_desc_s   duss_wl_codec_desc_t;

/* Function pointer types. These match the entry-point disassembly:
 *   - create_channel: (cfg*, channel**)
 *   - channel_create_codec: (codec_desc*, channel*) — argument order per
 *     WlVdecSource's call site (x0=this+0x230 [desc struct], x1=channel)
 *   - set_parm: (channel*, parm*)  (size is implicit, 168 bytes)
 *   - recv: (channel*, frame_out*, timeout_ms) */
typedef int (*wl_create_channel_t)(const duss_wl_channel_cfg_t *cfg, duss_wl_channel_t **out);
typedef int (*wl_destroy_channel_t)(duss_wl_channel_t *channel);
typedef int (*wl_channel_create_codec_t)(duss_wl_codec_desc_t *desc, duss_wl_channel_t *channel);
typedef int (*wl_channel_destroy_codec_t)(duss_wl_channel_t *channel);
typedef int (*wl_set_parm_t)(duss_wl_channel_t *channel, const void *parm);
typedef int (*wl_recv_on_t)(duss_wl_channel_t *channel);
typedef int (*wl_recv_off_t)(duss_wl_channel_t *channel);
typedef int (*wl_recv_t)(duss_wl_channel_t *channel, duss_wl_frame_t *frame, int timeout_ms);

static void *g_lib;
static duss_wl_channel_t *g_channel;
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
    /* libduml_frwk.so is where duss_wl_* is DEFINED. libOmxWlVdecSource
     * only imports them, so dlopening it would just pull in another
     * importer. */
    g_lib = dlopen("libduml_frwk.so", RTLD_NOW | RTLD_GLOBAL);
    if (!g_lib) {
        vlog("wlvdectap: dlopen libduml_frwk.so: %s", dlerror());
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
        vlog("wlvdectap: required duss_wl_* symbols missing from libduml_frwk.so");
        return -ENOSYS;
    }
    return 0;
}

int wl_open(void) {
    int rc = load_lib();
    if (rc < 0) return rc;

    /* The config struct is 2720 bytes and is normally JSON-driven
     * (/system/etc/wlm_cfg.json). We pass a zeroed buffer on purpose:
     * the first on-device launch will fail here, and the error code
     * tells us which field matters most. See the first-hardware
     * checklist in docs/liveview-tap.md. */
    duss_wl_channel_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);

    rc = g_create_channel(&cfg, &g_channel);
    if (rc != 0 || !g_channel) {
        vlog("wlvdectap: create_channel=%d channel=%p (expected until the JSON config loader is wired up)",
             rc, (void *)g_channel);
        return rc ? rc : -EIO;
    }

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
    /* duss_wl_recv fills a duss_wl_frame_t; the caller owns the
     * underlying buffer. Until we know the exact struct layout, use the
     * stack buffer at a size the disassembly strongly suggests (channel
     * stores a 42 KB-ish per-frame slot — see comments at top of file).
     * The scaffold just passes buf and relies on the lib to not write
     * past cap; this needs on-device verification. */
    (void)buf; (void)cap;
    /* Heap-allocated to keep the mod's thread stack small. */
    static duss_wl_frame_t s_frame;   /* ~64 KB; single-threaded recv path */
    memset(&s_frame, 0, sizeof s_frame);
    int rc = g_recv(g_channel, &s_frame, timeout_ms);
    if (rc != 0) return rc;
    /* TODO on hardware: parse `frame` for the encoded-data pointer and
     * length, copy into buf (bounded by cap), set *len. For now we
     * return -EAGAIN so the main loop stays alive. */
    *len = 0;
    return -EAGAIN;
}
