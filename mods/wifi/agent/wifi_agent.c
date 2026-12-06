/*
 * wifi_agent — client-mode WiFi bring-up for DJI Goggles 3.
 *
 * Does the recipe we extracted from /system/bin/start_wifi_hostapd.sh,
 * adapted for client mode (wpa_supplicant + udhcpc, not hostapd):
 *
 *   1. mkdir /data/misc/wifi && copy the board config
 *   2. insmod uwe5622_bsp_sdio.ko if not already loaded
 *   3. insmod sprdwl_ng.ko if not already loaded (creates wlan0)
 *   4. ifconfig wlan0 up
 *   5. write /data/misc/wifi/wpa_supplicant.conf from argv
 *   6. start wpa_supplicant (-B)
 *   7. udhcpc -i wlan0
 *
 * SELinux note: under enforcing in the `dji_glasses` domain, insmod and
 * writing the supplicant socket are typically denied. Run under
 * `./tg dev shell --permissive wifi_agent up ...` first to confirm the
 * recipe works end-to-end, then add a tgd SELinux policy exception for
 * this binary. Rule 4 (no DJI data in the repo) means the board config
 * stays on the device — we read it at runtime from /vendor and copy it
 * to /data; we never embed it.
 *
 * Usage:
 *   wifi_agent up <country> <ssid> [psk] [hidden]
 *   wifi_agent down
 *   wifi_agent status
 *
 * Exit codes: 0 = ok, 1 = error, 2 = bad usage.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define WIFI_DIR  "/data/misc/wifi"
#define SUPP_CONF "/data/misc/wifi/wpa_supplicant.conf"
#define BSP_MOD   "/system/lib/modules/uwe5622_bsp_sdio.ko"
#define WL_MOD    "/system/lib/modules/sprdwl_ng.ko"
#define BOARD_INI "/vendor/connectivity/wifi/wifi_board_config.ini"

static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("wifi_agent: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static void logf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("wifi_agent: ", stdout);
    vfprintf(stdout, fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
}

static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static int module_loaded(const char *name) {
    FILE *f = fopen("/proc/modules", "r");
    if (!f) return 0;
    char line[256];
    size_t nlen = strlen(name);
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, name, nlen) == 0 && line[nlen] == ' ') {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

static int run_cmd(const char *cmd) {
    logf("$ %s", cmd);
    int r = system(cmd);
    if (r == -1) return -1;
    if (WIFEXITED(r)) return WEXITSTATUS(r);
    return -2;
}

static int copy_file(const char *src, const char *dst) {
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) { close(in); return -1; }
    char buf[8192];
    ssize_t n;
    int err = 0;
    while ((n = read(in, buf, sizeof buf)) > 0) {
        char *p = buf;
        while (n > 0) {
            ssize_t m = write(out, p, (size_t)n);
            if (m <= 0) { err = 1; break; }
            p += m; n -= m;
        }
        if (err) break;
    }
    close(in);
    close(out);
    return err ? -1 : 0;
}

static int is_valid_country(const char *c) {
    if (!c || strlen(c) != 2) return 0;
    return isupper((unsigned char)c[0]) && isupper((unsigned char)c[1]);
}

/* Minimal escaping for embedding a user value inside wpa_supplicant.conf.
 * Reject bytes that would break the file format or let an attacker inject
 * extra `network={}` blocks: control chars, backslash, double-quote. */
static int safe_for_conf(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7f || *p == '\\' || *p == '"') return 0;
    }
    return 1;
}

static int write_supplicant_conf(const char *country, const char *ssid,
                                 const char *psk, int hidden) {
    FILE *f = fopen(SUPP_CONF, "w");
    if (!f) return -1;
    fprintf(f,
        "ctrl_interface=/data/misc/wifi/sockets\n"
        "ap_scan=1\n"
        "country=%s\n"
        "\n"
        "network={\n"
        "    ssid=\"%s\"\n",
        country, ssid);
    if (hidden) fprintf(f, "    scan_ssid=1\n");
    if (psk && psk[0]) {
        fprintf(f,
            "    psk=\"%s\"\n"
            "    key_mgmt=WPA-PSK\n",
            psk);
    } else {
        fprintf(f, "    key_mgmt=NONE\n");
    }
    fprintf(f, "}\n");
    fclose(f);
    chmod(SUPP_CONF, 0600);
    return 0;
}

static int bring_up(int argc, char **argv) {
    if (argc < 4) die("up: country ssid [psk] [hidden]");
    const char *country = argv[2];
    const char *ssid    = argv[3];
    const char *psk     = argc > 4 ? argv[4] : "";
    int hidden          = argc > 5 && strcmp(argv[5], "hidden") == 0;

    if (!is_valid_country(country) || strcmp(country, "XX") == 0) {
        die("country must be two uppercase letters (and not XX); got '%s'", country);
    }
    size_t slen = strlen(ssid);
    if (slen == 0 || slen > 32 || !safe_for_conf(ssid)) {
        die("ssid: 1..32 bytes, no control chars, no backslash/quote");
    }
    if (psk[0] != 0) {
        size_t plen = strlen(psk);
        if (plen < 8 || plen > 63 || !safe_for_conf(psk)) {
            die("psk: 0 (open) or 8..63 bytes, no control chars, no backslash/quote");
        }
    }

    /* 1. config dir */
    if (mkdir(WIFI_DIR, 0770) < 0 && errno != EEXIST) {
        die("mkdir %s: %s", WIFI_DIR, strerror(errno));
    }

    /* 2. board config */
    if (!file_exists(WIFI_DIR "/wifi_board_config.ini")) {
        if (file_exists(BOARD_INI)) {
            if (copy_file(BOARD_INI, WIFI_DIR "/wifi_board_config.ini") < 0) {
                die("copy board config: %s", strerror(errno));
            }
            logf("copied board config");
        } else {
            logf("note: %s missing; driver may fall back to a built-in default", BOARD_INI);
        }
    }

    /* 3. load modules */
    if (!module_loaded("uwe5622_bsp_sdio")) {
        if (run_cmd("insmod " BSP_MOD) != 0) die("insmod uwe5622_bsp_sdio.ko failed");
    }
    if (!module_loaded("sprdwl_ng")) {
        if (run_cmd("insmod " WL_MOD) != 0) die("insmod sprdwl_ng.ko failed");
        /* give the driver a moment to probe the SDIO device + create wlan0 */
        sleep(1);
    }

    /* 4. bring wlan0 up */
    if (run_cmd("ifconfig wlan0 up") != 0) die("ifconfig wlan0 up failed");

    /* 5. supplicant config */
    if (write_supplicant_conf(country, ssid, psk, hidden) < 0) {
        die("write %s: %s", SUPP_CONF, strerror(errno));
    }
    logf("wrote %s", SUPP_CONF);

    /* 6. start supplicant (idempotent-ish: kill any prior instance) */
    run_cmd("pkill -f 'wpa_supplicant.*wlan0' >/dev/null 2>&1; sleep 0.2");
    if (run_cmd("wpa_supplicant -B -i wlan0 -c " SUPP_CONF) != 0) {
        die("wpa_supplicant failed to start");
    }

    /* 7. DHCP */
    /* -t 5 attempts, -n: exit on failure instead of forking background daemon */
    if (run_cmd("busybox udhcpc -t 5 -n -i wlan0") != 0) {
        logf("udhcpc failed; wlan0 is associated but has no IP");
        return 1;
    }
    logf("up");
    return 0;
}

static int bring_down(void) {
    run_cmd("pkill -f 'wpa_supplicant.*wlan0' >/dev/null 2>&1");
    run_cmd("pkill -f 'udhcpc.*wlan0' >/dev/null 2>&1");
    run_cmd("ifconfig wlan0 down >/dev/null 2>&1");
    logf("down");
    return 0;
}

static int print_status(void) {
    /* parse `wpa_cli status` — exit non-zero if wlan0 missing or not associated */
    FILE *p = popen("wpa_cli -i wlan0 status 2>/dev/null", "r");
    if (!p) { puts("unknown: cannot run wpa_cli"); return 1; }
    char line[256];
    char state[64] = "unknown", ssid[96] = "", ip[64] = "";
    while (fgets(line, sizeof line, p)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *v = eq + 1;
        size_t vl = strlen(v);
        while (vl > 0 && (v[vl - 1] == '\n' || v[vl - 1] == '\r')) v[--vl] = 0;
        if (!strcmp(line, "wpa_state")) snprintf(state, sizeof state, "%s", v);
        else if (!strcmp(line, "ssid")) snprintf(ssid, sizeof ssid, "%s", v);
        else if (!strcmp(line, "ip_address")) snprintf(ip, sizeof ip, "%s", v);
    }
    int rc = pclose(p);
    (void)rc;
    printf("state=%s ssid=%s ip=%s\n", state, ssid, ip);
    return strcmp(state, "COMPLETED") == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc >= 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        printf("wifi_agent — client-mode WiFi bring-up for DJI Goggles 3.\n"
               "\n"
               "Usage:\n"
               "  wifi_agent up <country> <ssid> [psk] [hidden]\n"
               "                                connect to an AP (or open if psk omitted)\n"
               "  wifi_agent down               stop wpa_supplicant and bring wlan0 down\n"
               "  wifi_agent status             print interface + supplicant state\n"
               "  wifi_agent --help, -h         this message\n"
               "\n"
               "Exit codes: 0 = ok, 1 = runtime error, 2 = bad usage.\n"
               "Validation: country is two uppercase letters (not XX); ssid 1-32 bytes\n"
               "with no control chars / backslash / double-quote; psk open or 8-63\n"
               "bytes with the same character rules.\n"
               "SELinux: insmod and wpa_supplicant need the mod's domain to allow\n"
               "them; use `./tg start --permissive` the first time.\n");
        return 0;
    }
    if (argc < 2) {
        fprintf(stderr,
            "usage: wifi_agent up <country> <ssid> [psk] [hidden]\n"
            "       wifi_agent down\n"
            "       wifi_agent status\n"
            "       wifi_agent --help\n");
        return 2;
    }
    if (!strcmp(argv[1], "up"))     return bring_up(argc, argv);
    if (!strcmp(argv[1], "down"))   return bring_down();
    if (!strcmp(argv[1], "status")) return print_status();
    fprintf(stderr, "wifi_agent: unknown command '%s'\n", argv[1]);
    return 2;
}
