// SPDX-License-Identifier: AGPL-3.0-or-later
/* ap: hostapd serves the hotspot, dnsmasq hands out addresses (no gateway, no DNS). */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>

#include "net_internal.h"
#include "tg_contract.h"

#define DNSMASQ_WAIT_MS 2000

static int hostapd_conf(char *buf, size_t n, const char *ifname, const net_cfg_t *c) {
    const char *wpa = *c->psk ? "wpa=2\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\nwpa_passphrase=" : "";
    return snprintf(buf, n,
                    "interface=%s\ndriver=nl80211\nctrl_interface=%s\nssid=%s\nhw_mode=g\nchannel=%d\n"
                    "ieee80211n=1\nwmm_enabled=1\nauth_algs=1\n%s%s%s",
                    ifname, TG_WIFI_SOCKETS_DIR, c->ssid, c->channel, wpa, c->psk, *c->psk ? "\n" : "");
}

static int start_hostapd(const net_cfg_t *c, const char *ifname, char *err, size_t n) {
    char conf[NET_PATH_MAX], text[NET_CONF_MAX];
    sys_run_path(conf, sizeof conf, "hostapd.conf");
    if (sys_write_conf(conf, text, hostapd_conf(text, sizeof text, ifname, c), 1, err, n)) return -1;
    if (iface_flush(ifname, err, n)) return -1;
    const char *argv[] = { TG_WIFI_HOSTAPD, "-B", conf, NULL };
    if (sys_step("starting hostapd", argv, TG_WIFI_CMD_MS, err, n)) return -1;
    daemon_record("hostapd");
    return 0;
}

/* state=ENABLED; when hostapd_cli never answers, carry on */
static int wait_enabled(const char *ifname, const char *sock, char *err, size_t n) {
    char st[512], state[64] = "no state";
    const char *argv[] = { TG_WIFI_HOSTAPD_CLI, "-p", sock, "-i", ifname, "status", NULL };
    long long end = sys_ms() + TG_WIFI_AP_WAIT_MS;
    int answered = 0;
    for (;;) {
        if (sys_run(argv, 1000, st, sizeof st) == 0) {
            answered = 1;
            if (strstr(st, "state=ENABLED")) return 0;
            const char *s = strstr(st, "state=");
            if (s) snprintf(state, sizeof state, "%.*s", (int)strcspn(s, "\r\n"), s);
        }
        if (!daemon_alive("hostapd"))
            return net_fail(err, n, "hostapd exited right after starting (its log: logcat -s hostapd)");
        if (sys_ms() >= end)
            return answered ? net_fail(err, n, "hostapd did not reach ENABLED within %d s (%s)", TG_WIFI_AP_WAIT_MS / 1000, state) : 0;
        if (sys_nap(250)) return net_fail(err, n, "interrupted");
    }
}

static int set_address(const char *ifname, char *err, size_t n) {
    char cidr[32];
    snprintf(cidr, sizeof cidr, "%s/%d", TG_WIFI_AP_ADDRESS, TG_WIFI_AP_PREFIX);
    return iface_flush(ifname, err, n) || iface_add(ifname, cidr, err, n) || iface_up(ifname, err, n) ? -1 : 0;
}

static int start_dnsmasq(const char *ifname, char *err, size_t n) {
    char conf[NET_PATH_MAX], leases[NET_PATH_MAX], pid[NET_PATH_MAX], text[NET_CONF_MAX];
    sys_run_path(conf, sizeof conf, "dnsmasq.conf");
    sys_run_path(leases, sizeof leases, "dnsmasq.leases");
    daemon_pidfile(pid, sizeof pid, "dnsmasq");
    int len = snprintf(text, sizeof text,
                       "interface=%s\nbind-interfaces\nport=0\nuser=root\ndhcp-authoritative\nno-resolv\nno-hosts\n"
                       "dhcp-range=%s,%s,%s,%s\ndhcp-option=3\ndhcp-option=6\ndhcp-leasefile=%s\npid-file=%s\n",
                       ifname, TG_WIFI_DHCP_FIRST, TG_WIFI_DHCP_LAST, TG_WIFI_AP_NETMASK, TG_WIFI_DHCP_LEASE, leases, pid);
    if (sys_write_conf(conf, text, len, 0, err, n)) return -1;
    const char *argv[] = { TG_WIFI_DNSMASQ, "-C", conf, NULL };
    if (sys_step("starting dnsmasq", argv, TG_WIFI_CMD_MS, err, n)) return -1;
    daemon_record("dnsmasq");
    return 0;
}

/* what the host test cannot see: dnsmasq stays up, the address is there */
static int check_running(const char *ifname, char *err, size_t n) {
    long long end = sys_ms() + DNSMASQ_WAIT_MS;
    while (!daemon_alive("dnsmasq")) {
        if (sys_ms() >= end) return net_fail(err, n, "dnsmasq is not running after start");
        if (sys_nap(100)) return net_fail(err, n, "interrupted");
    }
    char got[INET_ADDRSTRLEN];
    if (iface_addr(ifname, got, sizeof got) < 0 || strcmp(got, TG_WIFI_AP_ADDRESS))
        return net_fail(err, n, "%s does not have %s after setup", ifname, TG_WIFI_AP_ADDRESS);
    return 0;
}

int ap_up(const net_cfg_t *c, net_addr_t *a, char *err, size_t n) {
    const char *ifname = a->ifname;
    char sock[NET_PATH_MAX];
    sys_sockets_dir(sock, sizeof sock);
    if (start_hostapd(c, ifname, err, n) || wait_enabled(ifname, sock, err, n) || set_address(ifname, err, n) ||
        start_dnsmasq(ifname, err, n) || (!wifi_dry_run() && check_running(ifname, err, n)))
        return -1;
    snprintf(a->ip, sizeof a->ip, "%s", TG_WIFI_AP_ADDRESS);
    return 0;
}
