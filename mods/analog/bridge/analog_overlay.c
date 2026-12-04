/*
 * analog_overlay — install/remove the analog variant overlay on the pigeon SDR chip.
 *
 * The goggles' dji_sdrs_agent reads /system/etc/dji.json at startup to build the
 * list of valid variants (wa520, wa233, …). On a variant switch it then hard-links
 * files from /vendor/modem_firmware/sparrow2/<variant>/ into the top-level dir, and
 * pigeon re-flashes from those on the next full OS boot.
 *
 * This bin adds an "analog" variant by:
 *   1. injecting a new multi_type_list entry into a copy of dji.json,
 *   2. bind-mounting that copy over /system/etc/dji.json (kernel-side overlay,
 *      no /system write — AGENTS.md rule 1 safe, fully reversible via umount),
 *   3. creating /vendor/modem_firmware/sparrow2/analog/ (user drops their
 *      custom encrypted .img files here; by default hard-linked from wa520),
 *   4. writing "analog" to /cali/sdr/nvram/pigeon_current_type,
 *   5. restarting dji_sdrs_agent via its service prop so it re-links.
 *
 * The chip is only re-flashed at full OS reboot. Service-restart is a dry run
 * from pigeon's perspective — no firmware change until reboot.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define STOCK_JSON   "/system/etc/dji.json"
#define MOD_ROOT     "/data/dji/mods/analog"
#define MODDED_JSON  MOD_ROOT "/dji.json.mod"
#define ACTIVE_FLAG  MOD_ROOT "/active"
#define VARIANT_FILE "/cali/sdr/nvram/pigeon_current_type"
#define SPARROW_DIR  "/vendor/modem_firmware/sparrow2"
#define WA520_DIR    SPARROW_DIR "/wa520"
#define ANALOG_DIR   SPARROW_DIR "/analog"
#define ENTRY_ASSET  "analog_entry.json"   /* resolved via TG_MOD_DIR */

static int run(const char *fmt, ...) {
    char cmd[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    fprintf(stderr, "+ %s\n", cmd);
    int rc = system(cmd);
    return rc == 0 ? 0 : -1;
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

static int write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    fclose(f);
    return w == len ? 0 : -1;
}

/* Inject the analog entry as the FIRST element of the multi_type_list.support_type
 * array in dji.json. Pure string surgery — find the opening "support_type": [ and
 * insert our block right after it. Fragile to dji.json schema changes, but keeps
 * the binary tiny (no JSON parser). */
static int build_modded_json(const char *entry_block) {
    char *json;
    size_t json_len;
    if (read_file(STOCK_JSON, &json, &json_len) < 0) {
        fprintf(stderr, "failed to read %s: %s\n", STOCK_JSON, strerror(errno));
        return -1;
    }
    const char *marker = "\"support_type\": [";
    char *at = strstr(json, marker);
    if (!at) {
        fprintf(stderr, "could not find \"support_type\" marker in %s\n", STOCK_JSON);
        free(json);
        return -1;
    }
    size_t prefix_len = at - json + strlen(marker);
    FILE *f = fopen(MODDED_JSON, "wb");
    if (!f) { free(json); return -1; }
    fwrite(json, 1, prefix_len, f);
    fputc('\n', f);
    fputs(entry_block, f);
    fwrite(json + prefix_len, 1, json_len - prefix_len, f);
    fclose(f);
    free(json);
    return 0;
}

static int cmd_status(const char *entry_block) {
    (void)entry_block;
    char buf[32] = {0};
    FILE *f = fopen(VARIANT_FILE, "r");
    if (f) { fread(buf, 1, sizeof buf - 1, f); fclose(f); }
    for (char *p = buf; *p; ++p) if (*p < 32) *p = 0;
    int active = access(ACTIVE_FLAG, F_OK) == 0;
    int overlaid = 0;
    FILE *mf = fopen("/proc/self/mountinfo", "r");
    if (mf) {
        char line[1024];
        while (fgets(line, sizeof line, mf)) {
            if (strstr(line, STOCK_JSON)) { overlaid = 1; break; }
        }
        fclose(mf);
    }
    int analog_dir = access(ANALOG_DIR, F_OK) == 0;

    printf("analog overlay status:\n");
    printf("  pigeon_current_type: %s\n", buf[0] ? buf : "(empty)");
    printf("  active flag:         %s\n", active ? "set" : "unset");
    printf("  /system/etc/dji.json overlaid: %s\n", overlaid ? "yes" : "no");
    printf("  %s dir exists:  %s\n", ANALOG_DIR, analog_dir ? "yes" : "no");
    return 0;
}

static int cmd_enable(const char *entry_block) {
    if (access(ACTIVE_FLAG, F_OK) == 0) {
        fprintf(stderr, "already enabled; run 'disable' first\n");
        return 1;
    }

    if (mkdir(MOD_ROOT, 0755) < 0 && errno != EEXIST) {
        fprintf(stderr, "mkdir %s: %s\n", MOD_ROOT, strerror(errno));
        return 1;
    }

    /* 1. build modded dji.json */
    if (build_modded_json(entry_block) < 0) return 1;

    /* 2. create /vendor/modem_firmware/sparrow2/analog/ with wa520 hard-links
     *    (user can later replace the .img files with their own). */
    if (run("mount -o remount,rw /vendor") < 0) return 1;
    if (run("mkdir -p " ANALOG_DIR) < 0) goto fail_rw;
    static const char *files[] = {
        "ap.img","cp.img","dsp.img","l1c.img","scp.img",
        "cp_nvram.bin","rf_nvram.bin","ipc.bin","pwr.bin","share_info.bin"
    };
    for (size_t i = 0; i < sizeof files / sizeof files[0]; ++i) {
        /* -f so a stale link is replaced; use hard link to share inode with wa520 */
        if (run("ln -f " WA520_DIR "/%s " ANALOG_DIR "/%s", files[i], files[i]) < 0) goto fail_rw;
    }

    /* 3. bind-mount modded dji.json over the stock one. Needs /system rw,
     *    but a bind doesn't write the block device, only kernel VFS. */
    if (run("mount -o remount,rw /system") < 0) goto fail_rw;
    if (mount(MODDED_JSON, STOCK_JSON, NULL, MS_BIND, NULL) < 0) {
        fprintf(stderr, "bind-mount %s over %s: %s\n", MODDED_JSON, STOCK_JSON, strerror(errno));
        run("mount -o remount,ro /system");
        goto fail_rw;
    }
    run("mount -o remount,ro /system");
    run("mount -o remount,ro /vendor");

    /* 4. write the variant pointer */
    if (write_file(VARIANT_FILE, "analog", 6) < 0) {
        fprintf(stderr, "write %s: %s\n", VARIANT_FILE, strerror(errno));
        umount(STOCK_JSON);
        return 1;
    }

    /* 5. restart dji_sdrs_agent so it re-reads dji.json and re-links /vendor paths */
    run("setprop dji.sdrs_agent_service 0");
    sleep(2);
    run("setprop dji.sdrs_agent_service 1");
    sleep(4);

    /* 6. flag active */
    int fd = open(ACTIVE_FLAG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);

    printf("analog overlay enabled. REBOOT required for pigeon to flash from /vendor/modem_firmware/sparrow2/analog/\n");
    return 0;

fail_rw:
    run("mount -o remount,ro /vendor");
    return 1;
}

static int cmd_disable(const char *entry_block) {
    (void)entry_block;
    /* 1. restore variant pointer + restart service */
    write_file(VARIANT_FILE, "wa520", 5);
    run("setprop dji.sdrs_agent_service 0");
    sleep(2);
    run("setprop dji.sdrs_agent_service 1");
    sleep(4);

    /* 2. unmount the dji.json overlay */
    if (umount(STOCK_JSON) < 0 && errno != EINVAL) {
        fprintf(stderr, "umount %s: %s\n", STOCK_JSON, strerror(errno));
        /* don't bail — try to clean up the rest */
    }

    /* 3. drop the /vendor/modem_firmware/sparrow2/analog/ folder */
    run("mount -o remount,rw /vendor");
    run("rm -rf " ANALOG_DIR);
    run("mount -o remount,ro /vendor");

    /* 4. clear active flag */
    unlink(ACTIVE_FLAG);
    unlink(MODDED_JSON);

    printf("analog overlay disabled. REBOOT recommended so pigeon reloads stock wa520.\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: analog_overlay {enable|disable|status}\n");
        return 2;
    }
    /* The mod's asset dir is passed as TG_MOD_DIR by tgd for menu-invoked bins. */
    const char *mod_dir = getenv("TG_MOD_DIR");
    char entry_path[512];
    char *entry_block = NULL;
    size_t entry_len = 0;
    if (mod_dir) {
        snprintf(entry_path, sizeof entry_path, "%s/assets/%s", mod_dir, ENTRY_ASSET);
        if (read_file(entry_path, &entry_block, &entry_len) < 0) {
            fprintf(stderr, "cannot read %s: %s\n", entry_path, strerror(errno));
            return 1;
        }
    } else {
        /* Fallback for standalone test invocation. */
        entry_block = strdup(
            "                        {\n"
            "                            \"drone_type\": 255,\n"
            "                            \"sdr_id\": 65535,\n"
            "                            \"drone_name\": \"analog\",\n"
            "                            \"firmware_fold\": \"analog\",\n"
            "                            \"nvram_fold\": \"nvram_wa520\",\n"
            "                            \"universal\": false\n"
            "                        },\n");
    }
    int rc;
    if      (!strcmp(argv[1], "enable"))  rc = cmd_enable(entry_block);
    else if (!strcmp(argv[1], "disable")) rc = cmd_disable(entry_block);
    else if (!strcmp(argv[1], "status"))  rc = cmd_status(entry_block);
    else { fprintf(stderr, "unknown subcommand: %s\n", argv[1]); rc = 2; }
    free(entry_block);
    return rc;
}
