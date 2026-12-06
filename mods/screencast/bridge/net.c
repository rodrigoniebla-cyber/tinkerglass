// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define BACKLOG 4
#define SNDBUF_BYTES (256 * 1024)
#define KEEPIDLE_S 10
#define KEEPINTVL_S 3
#define KEEPCNT 3
#define DISCOVERY_PER_SECOND 16
#define DISCOVERY_BATCH 32

static void report(char *err, size_t n, const char *what, int port) {
    if (err && n) snprintf(err, n, "%s %d: %s", what, port, strerror(errno));
}

static int bound_socket(int type, int port, int pktinfo, const char *what, char *err, size_t n) {
    if (port < 0 || port > 65535) {
        if (err && n) snprintf(err, n, "%s %d: out of range", what, port);
        errno = EINVAL;
        return -1;
    }
    int fd = socket(AF_INET, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) { report(err, n, what, port); return -1; }
    int one = 1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if ((type == SOCK_STREAM && setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) < 0) ||
        (pktinfo && setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &one, sizeof one) < 0) ||
        bind(fd, (struct sockaddr *)&a, sizeof a) < 0 ||
        (type == SOCK_STREAM && listen(fd, BACKLOG) < 0)) {
        int e = errno;
        report(err, n, what, port);
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

int net_listen(int port, char *err, size_t n) {
    return bound_socket(SOCK_STREAM, port, 0, "cannot listen on TCP port", err, n);
}

static void tune(int fd) {
    int one = 1, idle = KEEPIDLE_S, intvl = KEEPINTVL_S, cnt = KEEPCNT, buf = SNDBUF_BYTES;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof intvl);
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt);
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, sizeof buf);
}

int net_accept(int ls) {
    int fd = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
    if (fd >= 0) tune(fd);
    return fd;
}

int net_discovery_open(int udp_port, char *err, size_t n) {
    return bound_socket(SOCK_DGRAM, udp_port, 1, "cannot open UDP discovery port", err, n);
}

static long long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int rate_ok(void) {
    static long long window;
    static int sent;
    long long t = mono_ms();
    if (t - window >= 1000) { window = t; sent = 0; }
    return sent < DISCOVERY_PER_SECOND ? (sent++, 1) : 0;
}

typedef union {
    char buf[CMSG_SPACE(sizeof(struct in_pktinfo))];
    struct cmsghdr align;
} pktinfo_buf_t;

static void reply(int fd, const struct sockaddr_in *to, const struct in_pktinfo *pi, int tcp_port) {
    char ip[INET_ADDRSTRLEN], text[64];
    inet_ntop(AF_INET, &pi->ipi_spec_dst, ip, sizeof ip);
    int len = snprintf(text, sizeof text, "TGD! %s %d\n", ip, tcp_port);
    struct in_pktinfo out;
    memset(&out, 0, sizeof out);
    out.ipi_ifindex = pi->ipi_ifindex;
    out.ipi_spec_dst = pi->ipi_spec_dst;
    pktinfo_buf_t cb;
    memset(&cb, 0, sizeof cb);
    struct iovec iov = { text, (size_t)len };
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_name = (void *)to;
    m.msg_namelen = sizeof *to;
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = cb.buf;
    m.msg_controllen = sizeof cb.buf;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = IPPROTO_IP;
    c->cmsg_type = IP_PKTINFO;
    c->cmsg_len = CMSG_LEN(sizeof out);
    memcpy(CMSG_DATA(c), &out, sizeof out);
    (void)sendmsg(fd, &m, MSG_DONTWAIT | MSG_NOSIGNAL);
}

void net_discovery_handle(int fd, int tcp_port) {
    for (int i = 0; i < DISCOVERY_BATCH; i++) {
        char buf[16];
        struct sockaddr_in from;
        pktinfo_buf_t cb;
        struct iovec iov = { buf, sizeof buf };
        struct msghdr m;
        memset(&m, 0, sizeof m);
        m.msg_name = &from;
        m.msg_namelen = sizeof from;
        m.msg_iov = &iov;
        m.msg_iovlen = 1;
        m.msg_control = cb.buf;
        m.msg_controllen = sizeof cb.buf;
        ssize_t r = recvmsg(fd, &m, MSG_DONTWAIT);
        if (r < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (r != 4 || memcmp(buf, "TGD?", 4) || (m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || from.sin_family != AF_INET ||
            from.sin_port == 0)
            continue;
        struct in_pktinfo pi;
        int have = 0;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
            if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_PKTINFO && c->cmsg_len >= CMSG_LEN(sizeof pi)) {
                memcpy(&pi, CMSG_DATA(c), sizeof pi);
                have = 1;
            }
        if (!have) continue;
        if (!pi.ipi_spec_dst.s_addr) pi.ipi_spec_dst = pi.ipi_addr;
        uint32_t a = ntohl(pi.ipi_spec_dst.s_addr);
        if (!a || a == INADDR_BROADCAST || (a >> 28) == 0xe) continue;
        if (rate_ok()) reply(fd, &from, &pi, tcp_port);
    }
}
