// SPDX-License-Identifier: AGPL-3.0-or-later
/* udhcpc's script is this program itself, so the mod ships no shell script and sets the leased address with the
 * same code as ap. bound and renew set the leased address, deconfig clears it, leasefail and nak change nothing. */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>

#include "net_internal.h"

static int prefix_len(const char *mask) {
    int p = mask ? atoi(mask) : 0;
    return p > 0 && p <= 32 ? p : 24;
}

int wifi_dhcp_event(int argc, char **argv) {
    if (argc < 2) return -1;
    const char *ev = argv[1];
    int set = !strcmp(ev, "bound") || !strcmp(ev, "renew");
    if (!set && strcmp(ev, "deconfig")) return !strcmp(ev, "leasefail") || !strcmp(ev, "nak") ? 0 : -1;
    const char *ifname = getenv("interface");
    if (!ifname || !*ifname) return 1;
    iface_flush(ifname, NULL, 0);
    if (!set) return 0;
    const char *ip = getenv("ip");
    if (!ip || !*ip) return 1;
    char cidr[64];
    snprintf(cidr, sizeof cidr, "%s/%d", ip, prefix_len(getenv("mask")));
    return iface_add(ifname, cidr, NULL, 0) ? 1 : 0;
}
