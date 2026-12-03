/*
 * font_engine — swap the glyph atlas the goggles' UI draws from.
 *
 * STATUS v0.1: scaffold only. It reads the config, logs the chosen font
 * and exposes a menu entry. Glyph-atlas interposition isn't wired yet —
 * see RESEARCH.md for what we need to find out before v0.2.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <string.h>

#include "tg.h"

TG_MOD("font_engine");

static const tg_host *H;
static char g_font[32];

static void load_config(void) {
    char v[sizeof g_font];
    int n = H->cfg_get(NULL, "font", v, sizeof v);
    if (n <= 0) strcpy(g_font, "stock");
    else {
        v[sizeof v - 1] = 0;
        strcpy(g_font, v);
    }
}

static void on_select(void *ctx) {
    (void)ctx;
    load_config();
    TG_LOG(H, TG_INFO, "menu select: font=%s (interposer not wired yet)", g_font);
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    load_config();

    const tg_menu_api *menu = H->service_get(TG_SERVICE_MENU, TG_MENU_VERSION);
    if (menu) {
        tg_menu_item it = {
            .id = "font_engine.select",
            .label = "Font Engine",
            .subtitle = "Choose the OSD font",
            .on_select = on_select,
            .priority = 840,
        };
        menu->add(&it);
    }
    TG_LOG(H, TG_INFO, "scaffold ready (font=%s)", g_font);
    return 0;
}
