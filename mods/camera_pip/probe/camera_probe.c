/*
 * camera_probe — identify the Real View camera on the Goggles 3.
 *
 * Opens each /dev/v4l-subdev* read-only and asks it for its current media-bus
 * format via VIDIOC_SUBDEV_G_FMT (pad 0, ACTIVE which is what the stock
 * pipeline is running). Prints one line per subdev with width, height, and
 * the pixel format (media-bus code). The outward-facing camera is the one
 * with a natural-image resolution (e.g. 1280x720 / 1600x1200 mono).
 *
 * Non-claiming: VIDIOC_SUBDEV_G_FMT on an already-open pipeline is harmless.
 * We don't call VIDIOC_SUBDEV_S_FMT, so we can't disturb dji_camera3.
 *
 * Usage:
 *   camera_probe              print every v4l-subdev's active format
 *   camera_probe --json       machine-readable
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

static int read_name(const char *node, char *out, size_t cap) {
    char path[256];
    snprintf(path, sizeof path, "/sys/class/video4linux/%s/name", node);
    FILE *f = fopen(path, "r");
    if (!f) { out[0] = 0; return -1; }
    if (!fgets(out, (int)cap, f)) { out[0] = 0; fclose(f); return -1; }
    fclose(f);
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = 0;
    return 0;
}

static const char *mbus_name(unsigned code) {
    /* A few common media-bus codes — enough to tell YUV / Bayer / mono apart.
     * See include/uapi/linux/media-bus-format.h in the kernel. */
    switch (code) {
        case 0x1001: return "FIXED";
        case 0x2001: return "RGB444";
        case 0x2008: return "RGB565";
        case 0x100a: return "RGB888";
        case 0x1008: return "YUYV8_1X16";
        case 0x100f: return "UYVY8_1X16";
        case 0x2015: return "Y8_1X8";
        case 0x2016: return "Y10_1X10";
        case 0x2019: return "Y12_1X12";
        case 0x3001: return "SBGGR8";
        case 0x3011: return "SBGGR10";
        case 0x3014: return "SGBRG8";
        case 0x3013: return "SGRBG8";
        case 0x3015: return "SRGGB8";
    }
    return "?";
}

static int probe_one(const char *node, int json, int *printed_any) {
    char path[64];
    snprintf(path, sizeof path, "/dev/%s", node);
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    struct v4l2_subdev_format sfmt = {0};
    sfmt.pad = 0;
    sfmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    int rc = ioctl(fd, VIDIOC_SUBDEV_G_FMT, &sfmt);
    char name[128];
    read_name(node, name, sizeof name);
    if (rc == 0) {
        unsigned w = sfmt.format.width;
        unsigned h = sfmt.format.height;
        unsigned code = sfmt.format.code;
        if (json) {
            if (*printed_any) printf(",\n"); else printf("[\n");
            printf("  {\"node\":\"%s\",\"name\":\"%s\",\"width\":%u,\"height\":%u,\"code\":%u,\"format\":\"%s\"}",
                   node, name, w, h, code, mbus_name(code));
            *printed_any = 1;
        } else {
            printf("%-16s %-20s %5ux%-5u  code=0x%04x  (%s)\n", node, name, w, h, code, mbus_name(code));
        }
    } else if (!json) {
        /* Many subdevs are internal and don't have a pad-0 format — that's fine. */
        /* Uncomment for verbose debugging:
           fprintf(stderr, "%s (%s): %s\n", node, name, strerror(errno));
        */
    }
    close(fd);
    return rc;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("camera_probe — identify the Real View camera on the Goggles 3.\n"
                   "\n"
                   "Usage:\n"
                   "  camera_probe              print every v4l-subdev's active format\n"
                   "  camera_probe --json       machine-readable\n"
                   "  camera_probe --help, -h   this message\n"
                   "\n"
                   "Non-claiming: VIDIOC_SUBDEV_G_FMT on an already-open pipeline is\n"
                   "harmless. This tool never calls VIDIOC_SUBDEV_S_FMT, so dji_camera3\n"
                   "is undisturbed. Run under stock DJI boot for live formats.\n");
            return 0;
        }
    }
    int json = argc > 1 && (strcmp(argv[1], "--json") == 0);
    DIR *d = opendir("/dev");
    if (!d) { perror("/dev"); return 1; }
    struct dirent *de;
    char nodes[64][32];
    int n = 0;
    while ((de = readdir(d)) && n < 64) {
        if (strncmp(de->d_name, "v4l-subdev", 10) != 0) continue;
        strncpy(nodes[n], de->d_name, sizeof nodes[n] - 1);
        nodes[n][sizeof nodes[n] - 1] = 0;
        n++;
    }
    closedir(d);
    /* Sort numerically by trailing digits so output reads natural */
    for (int i = 1; i < n; i++) {
        for (int j = i; j > 0; j--) {
            long a = atol(nodes[j] + 10), b = atol(nodes[j - 1] + 10);
            if (a >= b) break;
            char tmp[32];
            memcpy(tmp, nodes[j], sizeof tmp);
            memcpy(nodes[j], nodes[j - 1], sizeof tmp);
            memcpy(nodes[j - 1], tmp, sizeof tmp);
        }
    }
    int printed = 0;
    if (!json) {
        printf("v4l-subdev probe (ACTIVE format, pad 0):\n");
    }
    for (int i = 0; i < n; i++) probe_one(nodes[i], json, &printed);
    if (json) {
        if (!printed) printf("[]\n"); else printf("\n]\n");
    } else if (!printed) {
        printf("(no subdevs reported a format; the pipeline may not be running)\n");
    }
    return 0;
}
