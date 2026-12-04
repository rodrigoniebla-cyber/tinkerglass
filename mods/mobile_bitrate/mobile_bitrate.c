/*
 * mobile_bitrate — runtime slider for the drone-to-goggles live-view
 * encoder bitrate.
 *
 * STATUS v0.1: scaffold only. It reads the config and logs the value.
 * The DUML message that actually changes the encoder bitrate is not yet
 * identified — see RESEARCH.md.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <stdlib.h>
#include <string.h>

#include "tg.h"

TG_MOD("mobile_bitrate");

static const tg_host *H;
static int g_bitrate_mbps = 20;

static void load_config(void) {
    char v[16];
    int n = H->cfg_get(NULL, "bitrate_mbps", v, sizeof v);
    if (n > 0) {
        int x = atoi(v);
        if (x < 5) x = 5;
        if (x > 80) x = 80;
        g_bitrate_mbps = x;
    }
}

static void on_select(void *ctx) {
    (void)ctx;
    load_config();
    TG_LOG(H, TG_INFO, "menu select: bitrate=%d Mb/s (DUML command not wired yet)",
           g_bitrate_mbps);
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    load_config();

    const tg_menu_api *menu = H->service_get(TG_SERVICE_MENU, TG_MENU_VERSION);
    if (menu) {
        tg_menu_item it = {
            .id = "mobile_bitrate.open",
            .label = "Mobile Bitrate",
            .subtitle = "Live-view encoder bitrate",
            .on_select = on_select,
            .priority = 830,
        };
        menu->add(&it);
    }
    TG_LOG(H, TG_INFO, "scaffold ready (bitrate=%d Mb/s)", g_bitrate_mbps);
    return 0;
}
