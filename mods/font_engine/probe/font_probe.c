/*
 * font_probe — find the baked-in glyph atlas in the goggles' UI binary.
 *
 * DJI's UI (dji_glasses) does not use freetype; there are no .ttf or .otf
 * files on the device. The glyph atlas has to live inside one of the
 * private shared libraries mapped into the UI process. This tool reads
 * /proc/<pid>/maps for dji_glasses and reports the largest read-only
 * ("r--p") regions — those are the candidate atlases. Compare sizes
 * across firmware revisions to narrow down which library owns it.
 *
 * Non-invasive: /proc/<pid>/maps is read-only metadata, same thing `pmap`
 * reads. We never ptrace or peek the memory itself.
 *
 * Usage:
 *   font_probe              list candidate read-only regions in dji_glasses
 *   font_probe --json       machine-readable
 *   font_probe <pid>        probe an arbitrary pid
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

static int pidof(const char *name) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    struct dirent *de;
    int found = -1;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        char path[64];
        snprintf(path, sizeof path, "/proc/%s/comm", de->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char comm[64] = {0};
        if (fgets(comm, sizeof comm, f)) {
            size_t n = strlen(comm);
            while (n > 0 && (comm[n - 1] == '\n' || comm[n - 1] == '\r')) comm[--n] = 0;
            if (strcmp(comm, name) == 0) {
                found = atoi(de->d_name);
                fclose(f);
                break;
            }
        }
        fclose(f);
    }
    closedir(d);
    return found;
}

struct region {
    unsigned long start, end;
    char perms[8];
    char path[256];
};

static int by_size_desc(const void *a, const void *b) {
    const struct region *ra = a, *rb = b;
    unsigned long sa = ra->end - ra->start, sb = rb->end - rb->start;
    if (sa < sb) return 1;
    if (sa > sb) return -1;
    return 0;
}

int main(int argc, char **argv) {
    int json = 0;
    int pid = -1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("font_probe — find the baked-in glyph atlas in dji_glasses.\n"
                   "\n"
                   "Usage:\n"
                   "  font_probe              list candidate r--p regions in dji_glasses\n"
                   "  font_probe <pid>        probe an arbitrary pid instead\n"
                   "  font_probe --json       machine-readable\n"
                   "  font_probe --help, -h   this message\n"
                   "\n"
                   "Non-invasive: reads /proc/<pid>/maps only. Never ptrace or peek.\n"
                   "The atlas is usually the biggest r--p page in a non-libc library.\n");
            return 0;
        }
        if (!strcmp(argv[i], "--json")) json = 1;
        else if (argv[i][0] >= '0' && argv[i][0] <= '9') pid = atoi(argv[i]);
        else if (argv[i][0] == '-') { fprintf(stderr, "usage: %s [--json] [<pid>]\n", argv[0]); return 2; }
    }
    if (pid < 0) {
        pid = pidof("dji_glasses");
        if (pid < 0) {
            fprintf(stderr, "font_probe: dji_glasses not running (boot into stock DJI, or pass a pid)\n");
            return 1;
        }
    }
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "font_probe: open %s: %s\n", path, strerror(errno)); return 1; }

    struct region *regs = NULL;
    size_t ncap = 0, n = 0;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        unsigned long s, e;
        char perms[8] = {0};
        unsigned long offset;
        int dev_major, dev_minor;
        unsigned long inode;
        char rest[512] = {0};
        int got = sscanf(line, "%lx-%lx %7s %lx %x:%x %lu %511[^\n]",
                         &s, &e, perms, &offset, &dev_major, &dev_minor, &inode, rest);
        if (got < 7) continue;
        if (perms[0] != 'r' || perms[1] == 'w' || perms[2] == 'x') continue; /* r--p only */
        /* Skip trivially small pages */
        if (e - s < 64 * 1024) continue;
        if (n >= ncap) {
            ncap = ncap ? ncap * 2 : 32;
            regs = realloc(regs, ncap * sizeof *regs);
            if (!regs) { fclose(f); fprintf(stderr, "oom\n"); return 1; }
        }
        regs[n].start = s;
        regs[n].end = e;
        strncpy(regs[n].perms, perms, sizeof regs[n].perms - 1);
        /* trim leading whitespace from rest */
        char *p = rest;
        while (*p == ' ' || *p == '\t') p++;
        strncpy(regs[n].path, p, sizeof regs[n].path - 1);
        regs[n].path[sizeof regs[n].path - 1] = 0;
        n++;
    }
    fclose(f);

    qsort(regs, n, sizeof *regs, by_size_desc);

    if (json) {
        printf("{\"pid\":%d,\"candidates\":[\n", pid);
        for (size_t i = 0; i < n; i++) {
            printf("  {\"start\":\"0x%lx\",\"end\":\"0x%lx\",\"size\":%lu,\"path\":\"%s\"}%s\n",
                   regs[i].start, regs[i].end, regs[i].end - regs[i].start,
                   regs[i].path, i + 1 < n ? "," : "");
        }
        printf("]}\n");
    } else {
        printf("font_probe: dji_glasses pid=%d — %zu candidate read-only regions (biggest first)\n", pid, n);
        printf("%-12s  %10s  %s\n", "ADDR", "SIZE", "PATH");
        for (size_t i = 0; i < n; i++) {
            printf("0x%010lx  %9lu  %s\n",
                   regs[i].start, regs[i].end - regs[i].start, regs[i].path);
        }
        printf("\nThe baked-in glyph atlas is one of these. Compare sizes across firmware "
               "versions:\natlases tend to be the biggest r--p page in a UI-side library that is "
               "not libc/libm/linker.\n");
    }
    free(regs);
    return 0;
}
