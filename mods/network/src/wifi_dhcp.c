// SPDX-License-Identifier: AGPL-3.0-or-later
/* udhcpc's script is this program itself, so the mod ships no shell script and sets the leased address with the
 * same code as ap. bound and renew set the leased address and record the lease (the holder renews it, wifi_join.c),
 * deconfig clears it, nak drops the record and the address, leasefail changes nothing (an unanswered renewal
 * keeps the lease until it ends). A renewal run (TG_DHCP_RENEWING set) keeps the address
 * through deconfig, and a lease for the address and prefix the interface has leaves it in place: connections on
 * it survive. A lease that cannot be recorded fails the event: the holder could not renew it. A new address
 * drops the old record first: a failure from there on leaves no lease the holder would keep the link for. */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "net_internal.h"

static int prefix_len(const char *mask) {
    int p = mask ? atoi(mask) : 0;
    return p > 0 && p <= 32 ? p : 24;
}

static void lease_drop(void) {
    char p[NET_PATH_MAX];
    sys_run_path(p, sizeof p, DHCP_LEASE_FILE);
    unlink(p);
}

/* The lease udhcpc reports (its `lease` seconds) and, with internet, its router and DNS servers
 * (udhcpc's `router` and `dns`, both space-separated lists). Keyed fields, the DNS list last: written
 * unkeyed, an absent router would make the first DNS server read back as the gateway.
 * -1 without a lease: a lease with no recorded end is never renewed. */
static int lease_record(const char *ifname, const char *ip, int internet) {
    char p[NET_PATH_MAX], b[384];
    const char *secs = getenv("lease");
    long s = secs ? atol(secs) : 0;
    if (s <= 0) return -1;
    sys_run_path(p, sizeof p, DHCP_LEASE_FILE);
    int k = snprintf(b, sizeof b, "ifname=%s ip=%s secs=%ld got=%lld", ifname, ip, s, sys_ms());
    if (k < 0 || (size_t)k >= sizeof b) return -1;
    /* a dry run's record is a fixture: its udhcpc does not run, so `lease()` keeps this one (any other
     * record in a dry run is stale, as in a real run). Marked before the lists, which run to the line's end. */
    if (wifi_dry_run()) {
        int e = snprintf(b + k, sizeof b - (size_t)k, " fixture=1");
        if (e < 0 || (size_t)e >= sizeof b - (size_t)k) return -1;
        k += e;
    }
    if (internet) {
        const char *router = getenv("router"), *dns = getenv("dns");
        /* the gateway is the first router in udhcpc's list (RFC 3442: the first is preferred) */
        char gw[INET_ADDRSTRLEN] = "";
        if (router) sscanf(router, "%15s", gw);
        if (gw[0]) {
            int e = snprintf(b + k, sizeof b - (size_t)k, " router=%s", gw);
            if (e < 0 || (size_t)e >= sizeof b - (size_t)k) return -1;
            k += e;
        }
        if (dns && *dns) {
            /* The list is optional: a long one must not cost the address. Whole servers are added while they
             * fit, so what is recorded stays a valid list and the lease itself is always published. */
            char list[96] = "";
            size_t at = 0;
            for (const char *s = dns; *s;) {
                while (*s == ' ') s++;
                const char *end = strchr(s, ' ');
                size_t len = end ? (size_t)(end - s) : strlen(s);
                if (!len) break;
                if (at + (at ? 1 : 0) + len >= sizeof list) break;
                if (at) list[at++] = ' ';
                memcpy(list + at, s, len);
                at += len;
                list[at] = 0;
                s += len;
            }
            if (list[0]) {
                int e = snprintf(b + k, sizeof b - (size_t)k, " dns=%s", list);
                if (e < 0 || (size_t)e >= sizeof b - (size_t)k) return -1;
                k += e;
            }
        }
    }
    int e = snprintf(b + k, sizeof b - (size_t)k, "\n");
    if (e < 0 || (size_t)e >= sizeof b - (size_t)k) return -1;
    k += e;
    return sys_publish(p, 0644, b, (size_t)k, 0) == 0 ? 0 : -1;
}

int wifi_dhcp_event(int argc, char **argv) {
    if (argc < 2) return -1;
    const char *ev = argv[1];
    int set = !strcmp(ev, "bound") || !strcmp(ev, "renew"), nak = !strcmp(ev, "nak");
    if (!set && !nak && strcmp(ev, "deconfig") && strcmp(ev, "leasefail")) return -1;
    /* only once this is udhcpc's script (net_main calls this first for every command line) */
    sys_share_group();
    if (nak) lease_drop();      /* the server took the address back (RFC 2131 4.4.4) */
    if (!strcmp(ev, "leasefail")) return 0;
    const char *ifname = getenv("interface");
    if (!ifname || !*ifname) return 1;
    if (nak) return iface_flush(ifname, NULL, 0) ? 1 : 0;
    if (!set) {
        const char *renewing = getenv("TG_DHCP_RENEWING");
        return renewing && *renewing ? 0 : iface_flush(ifname, NULL, 0) ? 1 : 0;
    }
    const char *ip = getenv("ip");
    if (!ip || !*ip) return 1;
    /* the mode the run is in, not the stored one: `network up join` starts a join while the saved
     * mode is hotspot, and the child is execl'd fresh. TG_NETWORK_MODE carries the effective mode. */
    net_cfg_t cfg;
    const char *forced = getenv("TG_NETWORK_MODE");
    if (forced && *forced) net_config_mode(&cfg, mode_parse(forced));
    else net_config(&cfg);
    const int internet = cfg.mode == NET_JOIN && cfg.internet;
    char now[INET_ADDRSTRLEN];
    int prefix = prefix_len(getenv("mask"));
    if (!wifi_dry_run() && iface_addr(ifname, now, sizeof now) == 0 && !strcmp(now, ip) && iface_prefix(ifname) == prefix)
        return lease_record(ifname, ip, internet) ? 1 : 0;
    lease_drop();
    if (iface_flush(ifname, NULL, 0)) return 1;
    char cidr[64];
    snprintf(cidr, sizeof cidr, "%s/%d", ip, prefix);
    if (iface_add(ifname, cidr, NULL, 0)) return 1;
    return lease_record(ifname, ip, internet) ? 1 : 0;
}
