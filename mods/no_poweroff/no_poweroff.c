/*
 * no_poweroff — keep the goggles on while the user is away.
 *
 * Writes the mod's own name to /sys/power/wake_lock while on, releases it
 * on /sys/power/wake_unlock when turned off. The Linux PM wake-lock path
 * blocks the Android idle-suspend that otherwise shuts the goggles down
 * after a few minutes with no input. It is NOT the path used by the
 * hard safety shutdowns (thermal cutoff, low-battery, kernel pm_power_off,
 * explicit `tgd power off`): those fire regardless of this lock.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tg.h"

TG_MOD("no_poweroff");

#define LOCK_NAME "tinkerglass_no_poweroff"
#define WAKE_LOCK   "/sys/power/wake_lock"
#define WAKE_UNLOCK "/sys/power/wake_unlock"

static const tg_host *H;

/* Write `name` to `path`. Returns 0 on success, -errno on failure. */
static int write_name(const char *path, const char *name) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    size_t n = strlen(name);
    ssize_t w = write(fd, name, n);
    int err = (w == (ssize_t)n) ? 0 : (errno ? -errno : -EIO);
    close(fd);
    return err;
}

/* Is our lock name currently listed in /sys/power/wake_lock? */
static int lock_held(void) {
    int fd = open(WAKE_LOCK, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    return strstr(buf, LOCK_NAME) != NULL;
}

static int set_enabled(int on) {
    int err = write_name(on ? WAKE_LOCK : WAKE_UNLOCK, LOCK_NAME);
    if (err) {
        TG_LOG(H, TG_ERROR, "%s %s: %s", on ? "lock" : "unlock",
               on ? WAKE_LOCK : WAKE_UNLOCK, strerror(-err));
        return err;
    }
    TG_LOG(H, TG_INFO, "wake-lock %s", on ? "held" : "released");
    return 0;
}

static void on_select_on(void *ctx)  { (void)ctx; set_enabled(1); }
static void on_select_off(void *ctx) { (void)ctx; set_enabled(0); }

static void on_select_status(void *ctx) {
    (void)ctx;
    TG_LOG(H, TG_INFO, "wake-lock %s", lock_held() ? "held" : "not held");
}

void tg_mod_changed(int what) {
    if (!(what & TG_CHANGED_CONFIG)) return;
    char v[8];
    int want = H->cfg_get(NULL, "enabled", v, sizeof v) > 0 && v[0] == '1';
    int held = lock_held();
    if (want != held) set_enabled(want);
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;

    const tg_menu_api *menu = H->service_get(TG_SERVICE_MENU, TG_MENU_VERSION);
    if (menu) {
        /* one top-level entry; its submenu holds on/off/status */
        tg_menu_item group = { .id = "no_poweroff", .label = "No idle power-off",
                               .icon_path = "mods/no_poweroff/assets/icon.rgba",
                               .priority = 420, .group = 1 };
        tg_menu_item on = { .id = "no_poweroff.on", .label = "On",
                            .subtitle = "Hold a wake-lock", .on_select = on_select_on,
                            .parent = "no_poweroff", .priority = 1 };
        tg_menu_item off = { .id = "no_poweroff.off", .label = "Off",
                             .subtitle = "Release the wake-lock", .on_select = on_select_off,
                             .parent = "no_poweroff", .priority = 2 };
        tg_menu_item st = { .id = "no_poweroff.status", .label = "Status",
                            .subtitle = "Is the wake-lock held", .on_select = on_select_status,
                            .parent = "no_poweroff", .priority = 3 };
        menu->add(&group);
        menu->add(&on);
        menu->add(&off);
        menu->add(&st);
    }

    char v[8];
    int want = H->cfg_get(NULL, "enabled", v, sizeof v) > 0 && v[0] == '1';
    if (want) set_enabled(1);
    TG_LOG(H, TG_INFO, "ready (enabled=%d)", want);
    return 0;
}
