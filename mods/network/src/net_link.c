// SPDX-License-Identifier: AGPL-3.0-or-later
/* The links the modes bring up. A USB Ethernet link (CDC NCM) is not here yet: its function would come from
 * core's USB mode (gadget and endpoint budget in boot.rc; still to be agreed), and its entry would configure
 * that interface and serve DHCP on it. A second link beside Wi-Fi needs its own daemons first: wifi_down stops
 * every daemon recorded in the run dir and resets wlan. The state file, the CLI and the holder stay as they
 * are (README "Links"). */
#include "net_internal.h"

static const net_link_t WIFI = { "wifi", wifi_up, wifi_down, wifi_alive };

const net_link_t *link_of(net_mode_t mode) {
    switch (mode) {
    case NET_AP:
    case NET_JOIN:
        return &WIFI;
    default:
        return NULL;
    }
}

void links_down(void) { WIFI.down(); }
