// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef TG_SCREENCAST_NET_H
#define TG_SCREENCAST_NET_H

#include <stddef.h>

int net_listen(int port, char *err, size_t n);
int net_accept(int ls);
int net_discovery_open(int udp_port, char *err, size_t n);
void net_discovery_handle(int fd, int tcp_port);

#endif
