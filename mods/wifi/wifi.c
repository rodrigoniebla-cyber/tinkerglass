/*
 * wifi — client-mode WiFi for DJI Goggles 3 (Unisoc UWE5622 via sprdwl_ng).
 *
 * STATUS v0.1: scaffold only. It reads the config and logs the plan; the
 * actual driver insmod + wpa_supplicant lifecycle isn't wired yet because
 * it needs SELinux policy additions and a root-capable shell launcher.
 * See RESEARCH.md for the recipe we extracted from
 * /system/bin/start_wifi_hostapd.sh and what v0.2 needs.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tg.h"

TG_MOD("wifi");

static const tg_host *H;
static int g_enabled;
static char g_ssid[64];
static char g_country[4];
static int g_hidden;

static void load_config(void) {
    char v[128];
    g_enabled = H->cfg_get(NULL, "enabled", v, sizeof v) > 0 && v[0] == '1';
    if (H->cfg_get(NULL, "ssid", v, sizeof v) > 0) {
        v[sizeof v - 1] = 0;
        strncpy(g_ssid, v, sizeof g_ssid - 1);
        g_ssid[sizeof g_ssid - 1] = 0;
    } else {
        g_ssid[0] = 0;
    }
    if (H->cfg_get(NULL, "country_code", v, sizeof v) > 0) {
        v[sizeof v - 1] = 0;
        strncpy(g_country, v, sizeof g_country - 1);
        g_country[sizeof g_country - 1] = 0;
    } else {
        strcpy(g_country, "XX");
    }
    g_hidden = H->cfg_get(NULL, "hidden", v, sizeof v) > 0 && v[0] == '1';
}

static void on_select(void *ctx) {
    (void)ctx;
    load_config();
    if (strcmp(g_country, "XX") == 0) {
        TG_LOG(H, TG_WARN, "country code not set; WiFi will not come up");
        return;
    }
    if (g_ssid[0] == 0) {
        TG_LOG(H, TG_WARN, "no SSID configured");
        return;
    }
    /* Fire the agent asynchronously; it logs its own progress. The menu
     * tap shouldn't block the UI thread. The PSK lives only on-device
     * (in the mod's config file) — we pass it as argv to the agent, which
     * is still a local-only process (no cross-process exposure that was
     * not already there). SELinux under enforcing will likely block the
     * agent's insmod + wpa_supplicant calls today; test with
     * `./tg dev shell --permissive wifi_agent up ...` first. */
    char psk[128];
    psk[0] = 0;
    (void)H->cfg_get(NULL, "psk", psk, sizeof psk);
    char cmd[512];
    int n = snprintf(cmd, sizeof cmd,
        "/vendor/tinkerglass/current/mods/wifi/bin/wifi_agent up %s \"%s\" \"%s\" %s &",
        g_country, g_ssid, psk, g_hidden ? "hidden" : "");
    if (n < 0 || (size_t)n >= sizeof cmd) {
        TG_LOG(H, TG_ERROR, "command too long");
        return;
    }
    int r = system(cmd);
    TG_LOG(H, TG_INFO, "spawned wifi_agent (exit code from shell: %d)", r);
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    load_config();
    const tg_menu_api *menu = H->service_get(TG_SERVICE_MENU, TG_MENU_VERSION);
    if (menu) {
        tg_menu_item it = {
            .id = "wifi.open",
            .label = "WiFi",
            .subtitle = "Connect to a network",
            .on_select = on_select,
            .priority = 820,
        };
        menu->add(&it);
    }
    TG_LOG(H, TG_INFO, "scaffold ready (enabled=%d ssid='%s' country=%s)",
           g_enabled, g_ssid, g_country);
    return 0;
}
