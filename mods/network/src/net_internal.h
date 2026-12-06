// SPDX-License-Identifier: AGPL-3.0-or-later
/* Paths, tools and limits: contract "network" and "wifi". */
#ifndef TG_NETWORK_INTERNAL_H
#define TG_NETWORK_INTERNAL_H

#include <arpa/inet.h>
#include <net/if.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/types.h>

typedef enum { NET_OFF, NET_AP, NET_JOIN } net_mode_t;

typedef struct {
    net_mode_t mode;
    char ssid[64];
    char psk[96];
    int channel;                /* ap only */
} net_cfg_t;

typedef struct {
    char ifname[IFNAMSIZ];
    char ip[INET_ADDRSTRLEN];
} net_addr_t;

/* One kind of link. Each mode names the link that brings it up: ap and join are Wi-Fi; a USB
 * Ethernet link (CDC NCM) would add a mode and an entry here (net_link.c, README "Links"). */
typedef struct {
    const char *name;
    /* 0 with the interface and its address, or -1 with the reason in err and everything undone */
    int (*up)(const net_cfg_t *c, const volatile sig_atomic_t *stop, net_addr_t *a, char *err, size_t n);
    void (*down)(void);
    /* the daemon that keeps mode up still runs */
    int (*alive)(net_mode_t mode);
} net_link_t;

const net_link_t *link_of(net_mode_t mode);
/* every link down, also what an earlier run left; idempotent */
void links_down(void);
const char *mode_name(net_mode_t mode);
net_mode_t mode_parse(const char *s);

#define NET_PATH_MAX 320
#define NET_CONF_MAX 1024

/* The host test (TG_WIFI_HOST_TEST) with $TG_WIFI_DRY_RUN set: commands and signals are appended to that
 * file instead of run; device paths are under $TG_WIFI_ROOT. */
#ifdef TG_WIFI_HOST_TEST
static inline int wifi_dry_run(void) {
    const char *p = getenv("TG_WIFI_DRY_RUN");
    return p && *p;
}
#else
static inline int wifi_dry_run(void) { return 0; }
#endif

/* net_cli.c */
int net_cli(int argc, char **argv);

/* net_config.c: $TG_CONFIG_FILE (config/network.conf); a missing or malformed value keeps the default */
void net_config(net_cfg_t *c);
int net_cfg_check(const net_cfg_t *c, char *err, size_t n);

/* wifi_sys.c */
int net_fail(char *err, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void sys_path(char *out, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void sys_run_path(char *out, size_t n, const char *name);
int sys_read(const char *path, char *buf, size_t n);
int sys_write(const char *path, mode_t mode, const char *text, size_t len);
void sys_mkdirs(const char *path, mode_t mode);
int sys_write_conf(const char *path, const char *text, int len, int for_daemon, char *err, size_t n);
void sys_sockets_dir(char *out, size_t n);
long long sys_ms(void);
void sys_stop_on(const volatile sig_atomic_t *flag);
int sys_nap(int ms);

enum { RUN_FAILED = -1, RUN_TIMEOUT = -2, RUN_SIGNALED = -3, RUN_STOPPED = -4 };
int sys_run(const char *const argv[], int ms, char *out, size_t n);
int sys_run_stoppable(const char *const argv[], int ms, char *out, size_t n);
int sys_failed(const char *what, int rc, int ms, const char *out, char *err, size_t n);
int sys_step(const char *what, const char *const argv[], int ms, char *err, size_t n);

pid_t proc_find(const char *comm);
/* start time of pid (clock ticks since boot) in the /proc directory proc; 0 when it is gone */
unsigned long long proc_start(const char *proc, pid_t pid);
int daemon_alive(const char *comm);
void daemon_record(const char *comm);
void daemon_pidfile(char *out, size_t n, const char *comm);
/* stops our daemons (by pidfile, proved by name, start time and config); how many were ours */
int daemons_stop(int ms);

/* wifi_iface.c */
int iface_find(char *out, size_t n);
int iface_bring(char *out, size_t n, char *err, size_t en);
int iface_addr(const char *ifname, char *out, size_t n);
int iface_flush(const char *ifname, char *err, size_t n);
int iface_add(const char *ifname, const char *cidr, char *err, size_t n);
int iface_up(const char *ifname, char *err, size_t n);
void iface_reset(const char *ifname);

/* wifi.c: refuses, touching nothing, while a hostapd or wpa_supplicant runs */
int wifi_up(const net_cfg_t *c, const volatile sig_atomic_t *stop, net_addr_t *a, char *err, size_t n);
void wifi_down(void);
int wifi_alive(net_mode_t mode);

/* wifi_ap.c, wifi_join.c: a->ifname is set; they set a->ip */
int ap_up(const net_cfg_t *c, net_addr_t *a, char *err, size_t n);
int join_up(const net_cfg_t *c, net_addr_t *a, char *err, size_t n);

/* wifi_dhcp.c: udhcpc runs this program as its script: the exit status for the event in argv[1], or -1
 * when it is none */
int wifi_dhcp_event(int argc, char **argv);

#endif
