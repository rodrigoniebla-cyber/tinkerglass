// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stdio.h>
#include <string.h>

#include "net_ask.h"

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    if (!strcmp(argv[1], "wanted")) {
        printf("wanted=%d\n", net_wanted());
    } else if (!strcmp(argv[1], "up")) {
        net_link_t l;
        char err[300];
        int rc = net_ask_up(NULL, &l, err, sizeof err);
        if (rc) printf("rc=%d err=%s\n", rc, err);
        else printf("rc=0 link=%s mode=%s if=%s ip=%s changed=%d\n", l.link, l.mode, l.ifname, l.ip, l.changed);
    } else if (!strcmp(argv[1], "down")) {
        net_ask_down();
        printf("down\n");
    } else return 2;
    return 0;
}
