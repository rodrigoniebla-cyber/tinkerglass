// SPDX-License-Identifier: AGPL-3.0-or-later
/* The interface: interface_prefix + digits with a wireless entry, or the one the driver brings when it is
 * loaded (with the board ini it reads at load). */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "net_internal.h"
#include "tg_contract.h"
#include "tg_network_contract.h"

#define RESET_MS 500

/* interface_prefix + digits, with a wireless entry: -1 for any other name, else its number */
static long wifi_number(const char *name) {
    size_t pl = strlen(TG_WIFI_INTERFACE_PREFIX);
    if (strncmp(name, TG_WIFI_INTERFACE_PREFIX, pl) || strlen(name) >= IFNAMSIZ || !isdigit((unsigned char)name[pl])) return -1;
    char *end, a[NET_PATH_MAX], b[NET_PATH_MAX];
    long num = strtol(name + pl, &end, 10);
    if (*end) return -1;
    sys_path(a, sizeof a, "/sys/class/net/%s/phy80211", name);
    sys_path(b, sizeof b, "/sys/class/net/%s/wireless", name);
    return access(a, F_OK) == 0 || access(b, F_OK) == 0 ? num : -1;
}

int iface_wifi(const char *ifname) { return wifi_number(ifname) >= 0; }

/* the lowest-numbered one */
int iface_find(char *out, size_t n) {
    char p[NET_PATH_MAX];
    sys_path(p, sizeof p, "/sys/class/net");
    DIR *d = opendir(p);
    if (!d) return -1;
    long best = -1;
    struct dirent *e;
    while ((e = readdir(d))) {
        long num = wifi_number(e->d_name);
        if (num >= 0 && (best < 0 || num < best)) {
            best = num;
            snprintf(out, n, "%s", e->d_name);
        }
    }
    closedir(d);
    return best < 0 ? -1 : 0;
}

/* Created once from board_ini_source, complete or not at all; DJI's own is never replaced: linkat() fails where
 * dji_network created it meanwhile, where rename() would overwrite it. The directory is DJI's: never created, and
 * no other name ever appears in it (I1): the copy is an unnamed O_TMPFILE until it is linked as the INI. */
static int board_ini(char *err, size_t n) {
    static char buf[32768];
    char dst[NET_PATH_MAX], src[NET_PATH_MAX], dir[NET_PATH_MAX], fdpath[32];
    sys_path(dst, sizeof dst, "%s", TG_WIFI_BOARD_INI);
    if (access(dst, F_OK) == 0) return 0;
    sys_path(src, sizeof src, "%s", TG_WIFI_BOARD_INI_SOURCE);
    int len = sys_read(src, buf, sizeof buf);
    if (len < 0) return net_fail(err, n, "no %s to copy to %s: %s", TG_WIFI_BOARD_INI_SOURCE, TG_WIFI_BOARD_INI, strerror(errno));
    if (len == 0 || (size_t)len == sizeof buf - 1) return net_fail(err, n, "cannot read %s", TG_WIFI_BOARD_INI_SOURCE);
    snprintf(dir, sizeof dir, "%s", dst);
    *strrchr(dir, '/') = 0;
    int fd = open(dir, O_TMPFILE | O_WRONLY | O_CLOEXEC, 0644);
    if (fd < 0) return net_fail(err, n, "cannot write %s: %s", TG_WIFI_BOARD_INI, strerror(errno));
    snprintf(fdpath, sizeof fdpath, "/proc/self/fd/%d", fd);
    int rc = write(fd, buf, (size_t)len) == len && fchmod(fd, 0644) == 0 && fsync(fd) == 0 ? linkat(AT_FDCWD, fdpath, AT_FDCWD, dst, AT_SYMLINK_FOLLOW) : -1;
    int e = errno;
    close(fd);
    if (rc < 0 && e != EEXIST) return net_fail(err, n, "cannot write %s: %s", TG_WIFI_BOARD_INI, strerror(e));
    return 0;
}

static int module_loaded(const char *name) {
    char p[NET_PATH_MAX];
    sys_path(p, sizeof p, "/sys/module/%s", name);
    return access(p, F_OK) == 0;
}

static int load_driver(char *err, size_t n) {
    if (module_loaded(TG_WIFI_MODULE_NAME)) return 0;
    if (!module_loaded(TG_WIFI_MODULE_DEP_NAME)) {
        const char *dep[] = { TG_WIFI_INSMOD, TG_WIFI_MODULE_DEP, NULL };
        if (sys_step("loading " TG_WIFI_MODULE_DEP_NAME, dep, TG_WIFI_CMD_MS, err, n)) return -1;
    }
    const char *drv[] = { TG_WIFI_INSMOD, TG_WIFI_MODULE, NULL };
    return sys_step("loading " TG_WIFI_MODULE_NAME, drv, TG_WIFI_IFACE_WAIT_MS, err, n);
}

static int wait_iface(char *out, size_t n, char *err, size_t en) {
    long long end = sys_ms() + TG_WIFI_IFACE_WAIT_MS;
    while (iface_find(out, n) < 0) {
        if (sys_ms() >= end)
            return net_fail(err, en, "no %s* interface within %d s of loading %s (kernel log: dmesg | grep sprd-wlan)",
                             TG_WIFI_INTERFACE_PREFIX, TG_WIFI_IFACE_WAIT_MS / 1000, TG_WIFI_MODULE_NAME);
        if (sys_nap(100)) return net_fail(err, en, "interrupted");
    }
    return 0;
}

int iface_bring(char *out, size_t n, char *err, size_t en) {
    if (iface_find(out, n) == 0) return 0;
    if (board_ini(err, en) || load_driver(err, en)) return -1;
    if (wifi_dry_run()) {
        snprintf(out, n, "%s0", TG_WIFI_INTERFACE_PREFIX);
        return 0;
    }
    return wait_iface(out, n, err, en);
}

int iface_addr(const char *ifname, char *out, size_t n) {
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    snprintf(ifr.ifr_name, sizeof ifr.ifr_name, "%s", ifname);
    int rc = ioctl(s, SIOCGIFADDR, &ifr);
    close(s);
    if (rc < 0) return -1;
    const struct sockaddr_in *a = (const struct sockaddr_in *)&ifr.ifr_addr;
    return inet_ntop(AF_INET, &a->sin_addr, out, (socklen_t)n) ? 0 : -1;
}

int iface_flush(const char *ifname, char *err, size_t n) {
    const char *argv[] = { TG_WIFI_IP, "addr", "flush", "dev", ifname, NULL };
    return sys_step("clearing the interface address", argv, TG_WIFI_CMD_MS, err, n);
}

int iface_add(const char *ifname, const char *cidr, char *err, size_t n) {
    const char *argv[] = { TG_WIFI_IP, "addr", "add", cidr, "dev", ifname, NULL };
    return sys_step("setting the interface address", argv, TG_WIFI_CMD_MS, err, n);
}

int iface_up(const char *ifname, char *err, size_t n) {
    const char *argv[] = { TG_WIFI_IP, "link", "set", ifname, "up", NULL };
    return sys_step("bringing the interface up", argv, TG_WIFI_CMD_MS, err, n);
}

/* the prefix length of its IPv4 address, or -1 */
int iface_prefix(const char *ifname) {
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    snprintf(ifr.ifr_name, sizeof ifr.ifr_name, "%s", ifname);
    int rc = ioctl(s, SIOCGIFNETMASK, &ifr);
    close(s);
    if (rc < 0) return -1;
    return __builtin_popcount(((const struct sockaddr_in *)&ifr.ifr_netmask)->sin_addr.s_addr);
}

/* no address, link down. DNS is cleared only when this link set it: an internet-off join or a hotspot never
 * touched netd's resolver, and clearing it would take DNS from programs that did not get theirs from us.
 * -1 when the resolver could not be cleared: the caller keeps the record that says it is ours, so a later
 * teardown tries again rather than leaving the servers in netd for good. */
int iface_reset(const char *ifname) {
    const char *flush[] = { TG_WIFI_IP, "addr", "flush", "dev", ifname, NULL };
    const char *down[] = { TG_WIFI_IP, "link", "set", ifname, "down", NULL };
    int dns = 0;
    iface_internet_off(ifname);
    if (iface_dns_owned() && iface_dns_off() < 0) dns = -1;
    sys_run(flush, RESET_MS, NULL, 0);
    sys_run(down, RESET_MS, NULL, 0);
    return dns;
}

/* The joined link as the goggles' internet: the DHCP router as the default route at TG_WIFI_INTERNET_METRIC
 * (a host's route on another interface, or on the USB link, still wins while its metric is lower), replacing a route an
 * earlier lease of this interface left (a renewal can hand out another router). 0 when set. */
int iface_internet(const char *ifname, const char *router) {
    if (!router || !*router || strspn(router, "0123456789.") != strlen(router) || strchr(router, '.') == NULL) {
        fprintf(stderr, "network: no usable router (%s): the internet route was not set\n", router ? router : "");
        return -1;
    }
    char b[128], metric[16];
    /* one argument per token: the toybox ip on the goggles does not split a route spec given as one */
    snprintf(metric, sizeof metric, "%d", TG_WIFI_INTERNET_METRIC);
    const char *del[] = { TG_WIFI_IP, "route", "del", "default", "dev", ifname, NULL };
    const char *add[] = { TG_WIFI_IP, "route", "add", "default", "via", router, "dev", ifname, "metric", metric, NULL };
    sys_run(del, TG_WIFI_CMD_MS, b, sizeof b);
    return sys_run(add, TG_WIFI_CMD_MS, b, sizeof b) == 0 ? 0 : -1;
}

/* the default route this link set, if it is still on that interface. 0 when it is gone (also when there was
 * none), -1 when it is still there: the caller keeps the record and retries. */
int iface_internet_off(const char *ifname) {
    const char *del[] = { TG_WIFI_IP, "route", "del", "default", "dev", ifname, NULL };
    if (sys_run(del, TG_WIFI_CMD_MS, NULL, 0) == 0) return 0;
    /* `ip route del` fails when there is no such route: ask whether one is left rather than treat that as a
     * failure to retry forever */
    const char *show[] = { TG_WIFI_IP, "route", "show", "default", "dev", ifname, NULL };
    char out[512] = "";
    if (sys_run(show, TG_WIFI_CMD_MS, out, sizeof out) != 0) return -1;
    return strstr(out, "default") ? -1 : 0;
}

/* Whether this program's link set netd's resolver. The holder and its DHCP script are separate
 * programs, so it is the state file's record that carries it across, not a variable. */
static int g_dns_owned;

int iface_dns_owned(void) { return g_dns_owned; }
void iface_dns_own(int owned) { g_dns_owned = owned; }

/* The lease's DNS servers where the C library looks for them. There is no resolv.conf on the goggles: netd's
 * resolver holds them, and a program asks it through bionic (libcurl's getaddrinfo included). ndc is netd's own
 * client; the net id is the one the default network has (dns_netid, 0). 0 when set. */
int iface_dns(const char *dns) {
    if (!dns || !*dns) return -1;
    char netid[16];
    snprintf(netid, sizeof netid, "%d", TG_WIFI_DNS_NETID);
    const char *argv[10];
    int n = 0;
    argv[n++] = TG_WIFI_NDC;
    argv[n++] = "resolver";
    argv[n++] = "setnetdns";
    argv[n++] = netid;
    argv[n++] = "";
    char servers[96];
    snprintf(servers, sizeof servers, "%s", dns);
    for (char *s = strtok(servers, " "); s && n < 9; s = strtok(NULL, " "))
        if (strspn(s, "0123456789.") == strlen(s) && strchr(s, '.')) argv[n++] = s;
    argv[n] = NULL;
    if (n <= 5) return -1;
    if (sys_run(argv, TG_WIFI_CMD_MS, NULL, 0) != 0) return -1;
    g_dns_owned = 1;
    return 0;
}

/* what iface_dns set. 0 when cleared, -1 when the command failed: ownership stays, so the caller retries and
 * a later teardown still clears it. */
int iface_dns_off(void) {
    char netid[16];
    snprintf(netid, sizeof netid, "%d", TG_WIFI_DNS_NETID);
    const char *argv[] = { TG_WIFI_NDC, "resolver", "clearnetdns", netid, NULL };
    if (sys_run(argv, TG_WIFI_CMD_MS, NULL, 0) != 0) return -1;
    g_dns_owned = 0;
    return 0;
}
