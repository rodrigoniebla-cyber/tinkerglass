// SPDX-License-Identifier: AGPL-3.0-or-later
/* join: wpa_supplicant associates (scans are asked for explicitly: no auto scan), udhcpc takes an address
 * with this program as its script (wifi_dhcp.c). */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "net_internal.h"
#include "tg_contract.h"

#define SCAN_EVERY_MS 6000
#define ADDR_WAIT_MS 3000

static int wpa_conf(char *buf, size_t n, const net_cfg_t *c) {
    int psk = *c->psk != 0;
    return snprintf(buf, n,
                    "ctrl_interface=%s\nupdate_config=0\np2p_disabled=1\nap_scan=1\nnetwork={\nssid=\"%s\"\nscan_ssid=1\n"
                    "%s%s%s}\n",
                    TG_WIFI_SOCKETS_DIR, c->ssid, psk ? "key_mgmt=WPA-PSK\npsk=\"" : "key_mgmt=NONE\n", c->psk,
                    psk ? "\"\n" : "");
}

static int start_wpa_supplicant(const net_cfg_t *c, const char *ifname, char *err, size_t n) {
    char conf[NET_PATH_MAX], text[NET_CONF_MAX];
    sys_run_path(conf, sizeof conf, "wpa_supplicant.conf");
    if (sys_write_conf(conf, text, wpa_conf(text, sizeof text, c), 1, err, n)) return -1;
    if (iface_flush(ifname, err, n) || iface_up(ifname, err, n)) return -1;
    const char *argv[] = { TG_WIFI_WPA_SUPPLICANT, "-B", "-Dnl80211", "-i", ifname, "-c", conf, NULL };
    if (sys_step("starting wpa_supplicant", argv, TG_WIFI_CMD_MS, err, n)) return -1;
    daemon_record("wpa_supplicant");
    return 0;
}

static int wait_associated(const net_cfg_t *c, const char *ifname, const char *sock, char *err, size_t n) {
    const char *status[] = { TG_WIFI_WPA_CLI, "-p", sock, "-i", ifname, "status", NULL };
    const char *scan[] = { TG_WIFI_WPA_CLI, "-p", sock, "-i", ifname, "scan", NULL };
    long long end = sys_ms() + TG_WIFI_JOIN_ASSOC_MS, next_scan = 0;
    for (;;) {
        char st[512];
        if (sys_run(status, 1000, st, sizeof st) == 0 && strstr(st, "wpa_state=COMPLETED")) return 0;
        if (!daemon_alive("wpa_supplicant"))
            return net_fail(err, n, "wpa_supplicant exited right after starting (its log: logcat -s wpa_supplicant)");
        if (sys_ms() >= end)
            return net_fail(err, n, "not connected to \"%s\" within %d s (wrong password or out of range)", c->ssid,
                             TG_WIFI_JOIN_ASSOC_MS / 1000);
        if (sys_ms() >= next_scan) {
            sys_run(scan, 1000, NULL, 0);
            next_scan = sys_ms() + SCAN_EVERY_MS;
        }
        if (sys_nap(250)) return net_fail(err, n, "interrupted");
    }
}

static int lease(const net_cfg_t *c, const char *ifname, char *err, size_t n) {
    char self[NET_PATH_MAX];
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    if (len <= 0) return net_fail(err, n, "cannot find the network program's own path: %s", strerror(errno));
    self[len] = 0;
    const char *argv[] = { TG_WIFI_BUSYBOX, "udhcpc", "-n", "-q", "-t", "4", "-T", "3", "-i", ifname, "-s", self, NULL };
    char out[256], what[96];
    int rc = sys_run_stoppable(argv, TG_WIFI_JOIN_DHCP_MS, out, sizeof out);
    if (rc == 0) return 0;
    snprintf(what, sizeof what, "getting a DHCP lease from \"%s\"", c->ssid);
    return sys_failed(what, rc, TG_WIFI_JOIN_DHCP_MS, out, err, n);
}

static int wait_address(const char *ifname, char *ip, size_t ipn, char *err, size_t n) {
    long long end = sys_ms() + ADDR_WAIT_MS;
    while (iface_addr(ifname, ip, ipn) < 0) {
        if (sys_ms() >= end) return net_fail(err, n, "DHCP finished but %s has no IPv4 address", ifname);
        if (sys_nap(100)) return net_fail(err, n, "interrupted");
    }
    return 0;
}

int join_up(const net_cfg_t *c, net_addr_t *a, char *err, size_t n) {
    const char *ifname = a->ifname;
    char sock[NET_PATH_MAX];
    sys_sockets_dir(sock, sizeof sock);
    if (start_wpa_supplicant(c, ifname, err, n) || wait_associated(c, ifname, sock, err, n) || lease(c, ifname, err, n))
        return -1;
    if (wifi_dry_run()) {
        snprintf(a->ip, sizeof a->ip, "192.168.1.50");
        return 0;
    }
    return wait_address(ifname, a->ip, sizeof a->ip, err, n);
}
