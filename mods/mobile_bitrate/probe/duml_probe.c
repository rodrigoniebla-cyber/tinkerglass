/*
 * duml_probe — map DUML endpoints on the goggles so we can find the one
 * that carries the live-view encoder bitrate setting.
 *
 * DUML (DJI Universal Markup Language) frames flow between the goggles and
 * the air unit over a serial link, and between DJI's own daemons over
 * character devices. We don't know yet which path owns the "set live-view
 * bitrate" message. This tool enumerates candidate endpoints without
 * opening them (/proc/<pid>/fd walking) and prints which daemon owns
 * each: compare before/after moving the stock bitrate slider to isolate
 * the one that carries the opcode.
 *
 * Non-invasive: no open(), no read() of a device another process owns.
 * Just /proc metadata.
 *
 * Usage:
 *   duml_probe             print candidate endpoints with their owners
 *   duml_probe --json      machine-readable
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_HOLDERS 8
#define MAX_PATH    256

struct endpoint {
    char path[MAX_PATH];
    int  holders[MAX_HOLDERS];
    char holder_comms[MAX_HOLDERS][32];
    int  nholders;
};

static int ep_cap = 0, ep_n = 0;
static struct endpoint *eps = NULL;

static int is_candidate(const char *path) {
    /* Serial ports (DUML air-unit link usually lives on one of these). */
    if (strncmp(path, "/dev/ttyS", 9) == 0) return 1;
    if (strncmp(path, "/dev/ttyUSB", 11) == 0) return 1;
    if (strncmp(path, "/dev/ttyACM", 11) == 0) return 1;
    if (strncmp(path, "/dev/ttySec", 11) == 0) return 1;
    /* DJI's own character devices; the ones named like comms endpoints
     * are plausible carriers for inter-daemon DUML. */
    if (strncmp(path, "/dev/dji_", 9) == 0) return 1;
    return 0;
}

static struct endpoint *find_or_add(const char *path) {
    for (int i = 0; i < ep_n; i++) {
        if (strcmp(eps[i].path, path) == 0) return &eps[i];
    }
    if (ep_n >= ep_cap) {
        ep_cap = ep_cap ? ep_cap * 2 : 32;
        eps = realloc(eps, (size_t)ep_cap * sizeof *eps);
        if (!eps) { fprintf(stderr, "oom\n"); exit(1); }
    }
    struct endpoint *e = &eps[ep_n++];
    memset(e, 0, sizeof *e);
    strncpy(e->path, path, sizeof e->path - 1);
    return e;
}

static void read_comm(int pid, char *out, size_t cap) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/comm", pid);
    FILE *f = fopen(path, "r");
    if (!f) { snprintf(out, cap, "?"); return; }
    if (!fgets(out, (int)cap, f)) { snprintf(out, cap, "?"); fclose(f); return; }
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = 0;
    fclose(f);
}

static void scan_pid(int pid) {
    char fddir[64];
    snprintf(fddir, sizeof fddir, "/proc/%d/fd", pid);
    DIR *d = opendir(fddir);
    if (!d) return;
    struct dirent *de;
    char comm[32]; comm[0] = 0;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        char link[MAX_PATH];
        snprintf(link, sizeof link, "%s/%s", fddir, de->d_name);
        char target[MAX_PATH];
        ssize_t rl = readlink(link, target, sizeof target - 1);
        if (rl <= 0) continue;
        target[rl] = 0;
        if (!is_candidate(target)) continue;
        if (!comm[0]) read_comm(pid, comm, sizeof comm);
        struct endpoint *e = find_or_add(target);
        /* dedupe holders per endpoint */
        int already = 0;
        for (int i = 0; i < e->nholders; i++) {
            if (e->holders[i] == pid) { already = 1; break; }
        }
        if (!already && e->nholders < MAX_HOLDERS) {
            e->holders[e->nholders] = pid;
            strncpy(e->holder_comms[e->nholders], comm, sizeof e->holder_comms[0] - 1);
            e->nholders++;
        }
    }
    closedir(d);
}

static void scan_all(void) {
    DIR *d = opendir("/proc");
    if (!d) { perror("/proc"); exit(1); }
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        int pid = atoi(de->d_name);
        if (pid <= 0) continue;
        scan_pid(pid);
    }
    closedir(d);
}

/* Also list candidate paths that nothing has open, so we see every device. */
static void list_unheld(int json, int *printed) {
    static const char *dirs[] = { "/dev", NULL };
    for (int i = 0; dirs[i]; i++) {
        DIR *d = opendir(dirs[i]);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d))) {
            char path[MAX_PATH];
            snprintf(path, sizeof path, "%s/%s", dirs[i], de->d_name);
            if (!is_candidate(path)) continue;
            int seen = 0;
            for (int j = 0; j < ep_n; j++) if (!strcmp(eps[j].path, path)) { seen = 1; break; }
            if (seen) continue;
            struct endpoint *e = find_or_add(path);
            (void)e;
        }
        closedir(d);
    }
    (void)json; (void)printed;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("duml_probe — map DUML endpoints and their owning daemons.\n"
                   "\n"
                   "Usage:\n"
                   "  duml_probe              list candidate endpoints with holders\n"
                   "  duml_probe --json       machine-readable\n"
                   "  duml_probe --help, -h   this message\n"
                   "\n"
                   "Non-invasive: /proc/<pid>/fd walking, no opens. Run twice around a\n"
                   "stock live-view bitrate slider move to isolate the opcode carrier.\n");
            return 0;
        }
    }
    int json = argc > 1 && strcmp(argv[1], "--json") == 0;
    scan_all();
    int printed = 0;
    list_unheld(json, &printed);
    if (json) {
        printf("[\n");
        for (int i = 0; i < ep_n; i++) {
            printf("  {\"path\":\"%s\",\"holders\":[", eps[i].path);
            for (int j = 0; j < eps[i].nholders; j++) {
                printf("%s{\"pid\":%d,\"comm\":\"%s\"}", j ? "," : "",
                       eps[i].holders[j], eps[i].holder_comms[j]);
            }
            printf("]}%s\n", i + 1 < ep_n ? "," : "");
        }
        printf("]\n");
    } else {
        printf("duml_probe: %d candidate endpoints\n", ep_n);
        printf("%-30s  OWNERS\n", "PATH");
        for (int i = 0; i < ep_n; i++) {
            printf("%-30s  ", eps[i].path);
            if (eps[i].nholders == 0) {
                printf("(unused)\n");
            } else {
                for (int j = 0; j < eps[i].nholders; j++) {
                    printf("%s%s(pid=%d)", j ? ", " : "",
                           eps[i].holder_comms[j], eps[i].holders[j]);
                }
                printf("\n");
            }
        }
        printf("\nTo find the live-view bitrate opcode: run this twice, once before you move\n"
               "the stock bitrate slider and once after, and compare which endpoint's holder\n"
               "changed state. Then sniff that endpoint with strace -p <pid> -e read,write.\n");
    }
    free(eps);
    return 0;
}
