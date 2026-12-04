/*
 * analog_overlay — install/remove the analog variant overlay on the pigeon SDR chip.
 *
 * Uses approach B (repurpose existing slot): /system is dm-verity-verified, so we
 * can't bind-mount over /system/etc/dji.json to add a new slot. Instead we take
 * over an existing slot the user is unlikely to use (default: wa530) and swap its
 * files in /vendor with user-supplied blobs. All five second-stage images
 * (ap/cp/dsp/l1c/scp.img) can be replaced; bootarea.img, *_nvram.bin, ipc.bin,
 * pwr.bin, share_info.bin stay stock.
 *
 * Flow on enable:
 *   1. Back up /vendor/modem_firmware/sparrow2/<slot>/ to MOD_ROOT/backup/<slot>/
 *   2. For each user-supplied file in MOD_ROOT/custom/, copy over the matching
 *      <slot>/<file> in /vendor (keeping backup intact).
 *   3. Write the slot name to /cali/sdr/nvram/pigeon_current_type.
 *   4. Restart dji_sdrs_agent via its service property.
 *   5. User reboots the goggles so pigeon actually flashes the new firmware.
 *
 * Flow on disable: restore files from backup, set pigeon_current_type back to
 * wa520, restart service. User reboot restores stock pigeon firmware.
 *
 * The chip is only re-flashed at full OS reboot. Service-restart just rebuilds
 * the top-level hardlinks from the selected slot folder.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <dirent.h>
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

#define MOD_ROOT     "/data/dji/mods/analog"
#define BACKUP_DIR   MOD_ROOT "/backup"
#define CUSTOM_DIR   MOD_ROOT "/custom"
#define ACTIVE_FLAG  MOD_ROOT "/active_slot"
#define VARIANT_FILE "/cali/sdr/nvram/pigeon_current_type"
#define SPARROW_DIR  "/vendor/modem_firmware/sparrow2"
#define DEFAULT_SLOT "wa530"       /* the slot we repurpose by default */
#define DEFAULT_FALLBACK "wa520"   /* the stock default to restore on disable */

static const char *SWAPPABLE_FILES[] = {
    "ap.img", "cp.img", "dsp.img", "l1c.img", "scp.img"
};
#define N_SWAPPABLE (sizeof SWAPPABLE_FILES / sizeof SWAPPABLE_FILES[0])

static int exec_av(char *const argv[]) {
    fprintf(stderr, "+");
    for (int i = 0; argv[i]; ++i) fprintf(stderr, " %s", argv[i]);
    fprintf(stderr, "\n");
    pid_t pid = fork();
    if (pid < 0) { fprintf(stderr, "  fork: %s\n", strerror(errno)); return -1; }
    if (pid == 0) {
        execve(argv[0], argv, (char *const[]){NULL});
        fprintf(stderr, "  execve %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fprintf(stderr, "  -> exit=%d (signal=%d)\n", WEXITSTATUS(st),
                WIFSIGNALED(st) ? WTERMSIG(st) : 0);
        return -1;
    }
    return 0;
}

static int mount_rw(const char *mp) { char *const av[] = { "/system/bin/mount", "-o", "remount,rw", (char *)mp, NULL }; return exec_av(av); }
static int mount_ro(const char *mp) { char *const av[] = { "/system/bin/mount", "-o", "remount,ro", (char *)mp, NULL }; return exec_av(av); }
static int setprop(const char *k, const char *v) { char *const av[] = { "/system/bin/setprop", (char *)k, (char *)v, NULL }; return exec_av(av); }
static int copyf(const char *src, const char *dst) {
    char *const av[] = { "/system/bin/cp", "-f", (char *)src, (char *)dst, NULL };
    return exec_av(av);
}

static int mkdirp(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    }
    mkdir(tmp, 0755);
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
}

static int read_file(const char *path, char **out, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(n + 1);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1, n, f) != (size_t)n) { free(buf); fclose(f); return -1; }
    buf[n] = 0;
    fclose(f);
    *out = buf;
    *len = n;
    return 0;
}

static int write_str_file(const char *path, const char *s) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t len = strlen(s);
    size_t w = fwrite(s, 1, len, f);
    fclose(f);
    return w == len ? 0 : -1;
}

static int cmd_status(const char *slot) {
    (void)slot;
    char buf[32] = {0};
    FILE *f = fopen(VARIANT_FILE, "r");
    if (f) { fread(buf, 1, sizeof buf - 1, f); fclose(f); }
    for (char *p = buf; *p; ++p) if (*p < 32) *p = 0;

    char active_slot[32] = "(none)";
    if (access(ACTIVE_FLAG, F_OK) == 0) {
        char *s = NULL; size_t n = 0;
        if (read_file(ACTIVE_FLAG, &s, &n) == 0) {
            for (char *p = s; *p; ++p) if (*p < 32) *p = 0;
            snprintf(active_slot, sizeof active_slot, "%s", s);
            free(s);
        }
    }

    printf("analog overlay status:\n");
    printf("  pigeon_current_type:    %s\n", buf[0] ? buf : "(empty)");
    printf("  active slot (if any):   %s\n", active_slot);

    int n_custom = 0;
    for (size_t i = 0; i < N_SWAPPABLE; ++i) {
        char p[256];
        snprintf(p, sizeof p, CUSTOM_DIR "/%s", SWAPPABLE_FILES[i]);
        if (access(p, F_OK) == 0) n_custom++;
    }
    printf("  custom files in %s: %d of %zu\n", CUSTOM_DIR, n_custom, N_SWAPPABLE);
    return 0;
}

static int cmd_enable(const char *slot) {
    if (access(ACTIVE_FLAG, F_OK) == 0) {
        fprintf(stderr, "already enabled; run 'disable' first\n");
        return 1;
    }

    char slot_dir[256];
    snprintf(slot_dir, sizeof slot_dir, SPARROW_DIR "/%s", slot);
    struct stat sst;
    if (stat(slot_dir, &sst) < 0 || !S_ISDIR(sst.st_mode)) {
        fprintf(stderr, "slot dir does not exist: %s\n", slot_dir);
        return 1;
    }

    /* 1. prepare backup target */
    char backup_dir[256];
    snprintf(backup_dir, sizeof backup_dir, BACKUP_DIR "/%s", slot);
    if (mkdirp(backup_dir) < 0) { perror("mkdirp backup"); return 1; }

    /* 2. back up the swappable files */
    for (size_t i = 0; i < N_SWAPPABLE; ++i) {
        char src[256], dst[256];
        snprintf(src, sizeof src, "%s/%s", slot_dir, SWAPPABLE_FILES[i]);
        snprintf(dst, sizeof dst, "%s/%s", backup_dir, SWAPPABLE_FILES[i]);
        if (copyf(src, dst) < 0) {
            fprintf(stderr, "backup %s -> %s failed\n", src, dst);
            return 1;
        }
    }

    /* 3. overwrite swappable files with user's customs (if present) */
    if (mount_rw("/vendor") < 0) return 1;
    int n_overwrote = 0;
    for (size_t i = 0; i < N_SWAPPABLE; ++i) {
        char cu[256], dst[256];
        snprintf(cu, sizeof cu, CUSTOM_DIR "/%s", SWAPPABLE_FILES[i]);
        snprintf(dst, sizeof dst, "%s/%s", slot_dir, SWAPPABLE_FILES[i]);
        if (access(cu, F_OK) == 0) {
            if (copyf(cu, dst) < 0) {
                fprintf(stderr, "copy custom %s -> %s failed\n", cu, dst);
                mount_ro("/vendor");
                return 1;
            }
            n_overwrote++;
        }
    }
    mount_ro("/vendor");
    fprintf(stderr, "overwrote %d of %zu slot files with user customs\n", n_overwrote, N_SWAPPABLE);

    /* 4. record active slot (also doubles as the enabled marker) */
    if (write_str_file(ACTIVE_FLAG, slot) < 0) {
        fprintf(stderr, "write %s: %s\n", ACTIVE_FLAG, strerror(errno));
        return 1;
    }

    /* 5. switch pigeon to this slot + bounce service */
    if (write_str_file(VARIANT_FILE, slot) < 0) {
        fprintf(stderr, "write %s: %s\n", VARIANT_FILE, strerror(errno));
        unlink(ACTIVE_FLAG);
        return 1;
    }
    setprop("dji.sdrs_agent_service", "0");
    sleep(2);
    setprop("dji.sdrs_agent_service", "1");
    sleep(4);

    printf("analog overlay enabled on slot '%s'. "
           "%d custom file(s) applied. REBOOT required for pigeon to flash.\n",
           slot, n_overwrote);
    return 0;
}

static int cmd_disable(const char *slot_hint) {
    (void)slot_hint;

    char slot[32] = DEFAULT_SLOT;
    char *s = NULL; size_t n = 0;
    if (read_file(ACTIVE_FLAG, &s, &n) == 0 && s && n > 0) {
        for (char *p = s; *p; ++p) if (*p < 32) *p = 0;
        snprintf(slot, sizeof slot, "%s", s);
        free(s);
    }

    /* 1. restore the slot files from backup */
    char slot_dir[256], backup_dir[256];
    snprintf(slot_dir,   sizeof slot_dir,   SPARROW_DIR "/%s", slot);
    snprintf(backup_dir, sizeof backup_dir, BACKUP_DIR "/%s",  slot);

    if (mount_rw("/vendor") < 0) return 1;
    int restored = 0;
    for (size_t i = 0; i < N_SWAPPABLE; ++i) {
        char src[256], dst[256];
        snprintf(src, sizeof src, "%s/%s", backup_dir, SWAPPABLE_FILES[i]);
        snprintf(dst, sizeof dst, "%s/%s", slot_dir, SWAPPABLE_FILES[i]);
        if (access(src, F_OK) == 0 && copyf(src, dst) == 0) restored++;
    }
    mount_ro("/vendor");
    fprintf(stderr, "restored %d of %zu slot files from backup\n", restored, N_SWAPPABLE);

    /* 2. return pigeon to the stock fallback */
    write_str_file(VARIANT_FILE, DEFAULT_FALLBACK);
    setprop("dji.sdrs_agent_service", "0");
    sleep(2);
    setprop("dji.sdrs_agent_service", "1");
    sleep(4);

    /* 3. clear the enabled marker */
    unlink(ACTIVE_FLAG);

    printf("analog overlay disabled, slot '%s' restored to stock. "
           "REBOOT recommended so pigeon reloads stock " DEFAULT_FALLBACK ".\n", slot);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
            "usage: analog_overlay {enable|disable|status} [slot]\n"
            "       slot defaults to " DEFAULT_SLOT " (an existing variant the\n"
            "       mod repurposes). Supply your own encrypted .img files in\n"
            "       " CUSTOM_DIR "/ before enabling.\n");
        return 2;
    }
    const char *slot = (argc >= 3) ? argv[2] : DEFAULT_SLOT;

    /* make sure the mod data dir exists */
    mkdirp(MOD_ROOT);
    mkdirp(CUSTOM_DIR);

    int rc;
    if      (!strcmp(argv[1], "enable"))  rc = cmd_enable(slot);
    else if (!strcmp(argv[1], "disable")) rc = cmd_disable(slot);
    else if (!strcmp(argv[1], "status"))  rc = cmd_status(slot);
    else { fprintf(stderr, "unknown subcommand: %s\n", argv[1]); rc = 2; }
    return rc;
}
