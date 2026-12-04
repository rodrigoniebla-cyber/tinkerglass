/*
 * camera_pip — overlay the goggles' outward-facing (Real View) camera on the
 * main picture as a picture-in-picture.
 *
 * STATUS v0.1: scaffold only. Registers the menu entry, reads the config,
 * logs intent, but does NOT yet capture camera frames or composite them.
 * See mods/camera_pip/RESEARCH.md for the recon done so far and what is
 * still needed (identifying which /dev/v4l-subdev is Real View, picking a
 * composite path through core.display, and avoiding contention with the
 * stock camera service).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <stdlib.h>
#include <string.h>

#include "tg.h"

TG_MOD("camera_pip");

static const tg_host *H;

typedef enum { CORNER_TL, CORNER_TR, CORNER_BL, CORNER_BR } corner_t;

static int g_enabled;
static corner_t g_corner = CORNER_TR;
static int g_size_pct = 25;

static corner_t parse_corner(const char *s) {
    if (!s) return CORNER_TR;
    if (!strcmp(s, "top-left")) return CORNER_TL;
    if (!strcmp(s, "top-right")) return CORNER_TR;
    if (!strcmp(s, "bottom-left")) return CORNER_BL;
    if (!strcmp(s, "bottom-right")) return CORNER_BR;
    return CORNER_TR;
}

static void load_config(void) {
    char v[32];
    g_enabled = H->cfg_get(NULL, "enabled", v, sizeof v) > 0 && v[0] == '1';
    if (H->cfg_get(NULL, "corner", v, sizeof v) > 0) g_corner = parse_corner(v);
    int n = 25;
    if (H->cfg_get(NULL, "size_pct", v, sizeof v) > 0) {
        n = atoi(v);
        if (n < 10) n = 10;
        if (n > 50) n = 50;
    }
    g_size_pct = n;
}

static void on_toggle(void *ctx) {
    (void)ctx;
    /* v0.1 is read-only: the mod re-reads the config so a change made in the
     * web app is picked up. Writing back goes through the host settings UI,
     * not the mod itself (no cfg_set in the SDK). */
    load_config();
    TG_LOG(H, TG_INFO, "menu select: enabled=%d corner=%d size=%d%% (compositor not wired yet)",
           g_enabled, g_corner, g_size_pct);
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    load_config();

    const tg_menu_api *menu = H->service_get(TG_SERVICE_MENU, TG_MENU_VERSION);
    if (menu) {
        tg_menu_item it = {
            .id = "camera_pip.toggle",
            .label = "Camera PiP",
            .subtitle = "Toggle Real View overlay",
            .on_select = on_toggle,
            .priority = 850,
        };
        menu->add(&it);
    }
    TG_LOG(H, TG_INFO, "scaffold ready (enabled=%d, corner=%d, size=%d%%)",
           g_enabled, g_corner, g_size_pct);
    return 0;
}
