// SPDX-License-Identifier: AGPL-3.0-or-later
/* The mod's config file (key=value lines; the first of a key wins), and what hostapd and wpa_supplicant
 * accept unescaped. */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>

#include "net_internal.h"
#include "tg_contract.h"

#define DEFAULT_SSID "tinkerglass"
#define DEFAULT_PSK "tinkerglass"
#define DEFAULT_CHANNEL 6
#define CONFIG_MAX 8192

static int value(const char *text, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    for (const char *l = text; *l;) {
        if (!strncmp(l, key, kl) && l[kl] == '=') {
            size_t len = strcspn(l + kl + 1, "\r\n");
            if (len >= n) len = n - 1;
            memcpy(out, l + kl + 1, len);
            out[len] = 0;
            return 1;
        }
        const char *nl = strchr(l, '\n');
        if (!nl) break;
        l = nl + 1;
    }
    return 0;
}

static int channel_or(const char *s, int def) {
    char *end;
    long v = strtol(s, &end, 10);
    if (!*s || *end) return def;
    return v < TG_WIFI_CHANNEL_MIN ? TG_WIFI_CHANNEL_MIN : v > TG_WIFI_CHANNEL_MAX ? TG_WIFI_CHANNEL_MAX : (int)v;
}

const char *mode_name(net_mode_t m) { return m == NET_AP ? "ap" : m == NET_JOIN ? "join" : "off"; }

net_mode_t mode_parse(const char *s) { return !strcmp(s, "ap") ? NET_AP : !strcmp(s, "join") ? NET_JOIN : NET_OFF; }

void net_config(net_cfg_t *c) {
    memset(c, 0, sizeof *c);
    c->mode = NET_OFF;
    snprintf(c->ssid, sizeof c->ssid, "%s", DEFAULT_SSID);
    snprintf(c->psk, sizeof c->psk, "%s", DEFAULT_PSK);
    c->channel = DEFAULT_CHANNEL;

    char path[NET_PATH_MAX], text[CONFIG_MAX], v[128];
    const char *env = getenv("TG_CONFIG_FILE");
    if (env && *env) snprintf(path, sizeof path, "%s", env);
    else sys_path(path, sizeof path, "%s/" TG_NETWORK_MOD ".conf", TG_PATH_CONFIG);
    if (sys_read(path, text, sizeof text) < 0) return;
    if (value(text, "mode", v, sizeof v)) c->mode = mode_parse(v);
    value(text, "ssid", c->ssid, sizeof c->ssid);
    value(text, "psk", c->psk, sizeof c->psk);
    if (value(text, "channel", v, sizeof v)) c->channel = channel_or(v, c->channel);
}

static int bad_text(const char *s, int ascii) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7f || *p == '"' || *p == '\\' || (ascii && *p > 0x7e)) return 1;
    return 0;
}

int net_cfg_check(const net_cfg_t *c, char *err, size_t n) {
    size_t sl = strlen(c->ssid), pl = strlen(c->psk);
    if (sl < 1 || sl > TG_WIFI_SSID_MAX) return net_fail(err, n, "ssid must be 1 to %d bytes", TG_WIFI_SSID_MAX);
    if (bad_text(c->ssid, 0)) return net_fail(err, n, "ssid cannot contain quotes, backslashes or control characters");
    if (pl && (pl < TG_WIFI_PSK_MIN || pl > TG_WIFI_PSK_MAX))
        return net_fail(err, n, "psk must be empty (open network) or %d to %d characters", TG_WIFI_PSK_MIN, TG_WIFI_PSK_MAX);
    if (bad_text(c->psk, 1)) return net_fail(err, n, "psk cannot contain quotes, backslashes, control or non-ASCII characters");
    if (c->mode == NET_AP && (c->channel < TG_WIFI_CHANNEL_MIN || c->channel > TG_WIFI_CHANNEL_MAX))
        return net_fail(err, n, "channel must be %d to %d", TG_WIFI_CHANNEL_MIN, TG_WIFI_CHANNEL_MAX);
    return 0;
}
