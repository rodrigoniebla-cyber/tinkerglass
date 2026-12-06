// SPDX-License-Identifier: AGPL-3.0-or-later
/* The Wi-Fi link: the goggles' hotspot (ap) or a network they join (join). */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "net_internal.h"
#include "tg_contract.h"

static char g_if[IFNAMSIZ];
static int g_used;                      /* wifi_up configured g_if: wifi_down takes it down */

/* DJI's dji_network owns the radio while its Wi-Fi is on */
static int refuse_if_taken(char *err, size_t n) {
    static const char *const owners[] = { "hostapd", "wpa_supplicant" };
    for (size_t i = 0; i < sizeof owners / sizeof *owners; i++) {
        pid_t pid = proc_find(owners[i]);
        if (pid)
            return net_fail(err, n, "%s is already running (pid %d): DJI's Wi-Fi service owns the radio; turn the goggles' Wi-Fi off first (nothing was touched)",
                            owners[i], (int)pid);
    }
    return 0;
}

static int bring_up(const net_cfg_t *c, net_addr_t *a, char *err, size_t n) {
    if (iface_bring(a->ifname, sizeof a->ifname, err, n)) return -1;
    snprintf(g_if, sizeof g_if, "%s", a->ifname);
    g_used = 1;
    return c->mode == NET_AP ? ap_up(c, a, err, n) : join_up(c, a, err, n);
}

int wifi_up(const net_cfg_t *c, const volatile sig_atomic_t *stop, net_addr_t *a, char *err, size_t n) {
    if (err && n) err[0] = 0;
    memset(a, 0, sizeof *a);
    if (c->mode != NET_AP && c->mode != NET_JOIN) return net_fail(err, n, "not a Wi-Fi mode");
    if (net_cfg_check(c, err, n)) return -1;
    char dir[NET_PATH_MAX];
    sys_run_path(dir, sizeof dir, "");
    sys_mkdirs(dir, 0771);
    daemons_stop(TG_WIFI_DOWN_MS);
    if (refuse_if_taken(err, n)) return -1;
    sys_stop_on(stop);
    int rc = bring_up(c, a, err, n);
    sys_stop_on(NULL);
    if (rc) wifi_down();
    return rc;
}

/* Also what an earlier run left (our daemons, by pidfile); idempotent. The interface is reset only when this
 * run configured it or one of our daemons was running, and never while a hostapd or wpa_supplicant that is not
 * ours runs: DJI's Wi-Fi may hold it. */
void wifi_down(void) {
    int ours = daemons_stop(TG_WIFI_DOWN_MS);
    int mine = g_used || ours;
    if (mine && !proc_find("hostapd") && !proc_find("wpa_supplicant") && (g_if[0] || iface_find(g_if, sizeof g_if) == 0))
        iface_reset(g_if);
    static const char *const files[] = { "hostapd.conf", "wpa_supplicant.conf", "dnsmasq.conf", "dnsmasq.leases" };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        char p[NET_PATH_MAX];
        sys_run_path(p, sizeof p, files[i]);
        unlink(p);
    }
    g_used = 0;
}

int wifi_alive(net_mode_t mode) { return daemon_alive(mode == NET_AP ? "hostapd" : "wpa_supplicant"); }
