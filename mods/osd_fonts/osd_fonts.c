/*
 * osd_fonts — the flight OSD overlay in a different typeface.
 *
 * When a flight controller sends an OSD (Betaflight / INAV "custom OSD"), the goggles draw it from
 * four bitmap font atlases: MxDisplayPort{BF,INAV}{HD,Auto}Font. Each is a 16-column character grid
 * whose cell index is `code = row*16 + col`, and which of the four is used depends on the Canvas
 * layout (30x16 default / 53x20 HD) and the FC type (BF / INAV) setting.
 *
 * The UI fetches the active atlas with EwLoadResource(descriptor, vmt_ResourcesBitmap), so this mod
 * interposes that one function: for the four atlas descriptors it hands the engine an object built
 * from our own sheet instead, and passes every other resource through untouched. A .dpf file
 * (mods/osd_fonts/gen_dpf.py) holds the four sheets — same size and code order as the stock ones,
 * EW-compressed pixels — so nothing else has to change: the renderer still scrolls one cell at a
 * time and every element keeps its position.
 *
 * `font=dji` serves nothing at all, which keeps the OSD byte-identical to stock. Icons and the
 * goggles' own UI fonts are not touched by this mod.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tg.h"

TG_MOD("osd_fonts");

/* ---- the .dpf file ----------------------------------------------------------- */

/* DPF1, u16 version, u16 count, then per sheet a 64-byte header:
 *   char name[32]; u16 cell_w, cell_h, frame_w, frame_h, cols, rows; u32 data_off */
enum { DPF_HEADER = 64, DPF_MAX_SHEETS = 8 };

typedef struct {
    char name[32];
    unsigned short cell_w, cell_h, frame_w, frame_h, cols, rows;
    unsigned int data_off;
} dpf_sheet;

static unsigned char *g_file;
static size_t g_file_len;
static dpf_sheet g_sheet[DPF_MAX_SHEETS];
static int g_sheets;

static unsigned short rd16(const unsigned char *p) { return (unsigned short)(p[0] | (p[1] << 8)); }
static unsigned int rd32(const unsigned char *p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) |
           ((unsigned int)p[3] << 24);
}

static int load_file(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size < 8 + DPF_HEADER) return -1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    unsigned char *buf = malloc((size_t)st.st_size);
    if (!buf) { close(fd); return -1; }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got != (size_t)st.st_size || memcmp(buf, "DPF1", 4) != 0 || rd16(buf + 4) != 1) {
        free(buf);
        return -1;
    }
    int count = rd16(buf + 6);
    if (count < 1 || count > DPF_MAX_SHEETS || 8 + (size_t)DPF_HEADER * count > got) {
        free(buf);
        return -1;
    }
    for (int i = 0; i < count; i++) {
        const unsigned char *h = buf + 8 + (size_t)DPF_HEADER * i;
        memcpy(g_sheet[i].name, h, 32);
        g_sheet[i].name[31] = 0;
        g_sheet[i].cell_w = rd16(h + 32);
        g_sheet[i].cell_h = rd16(h + 34);
        g_sheet[i].frame_w = rd16(h + 36);
        g_sheet[i].frame_h = rd16(h + 38);
        g_sheet[i].cols = rd16(h + 40);
        g_sheet[i].rows = rd16(h + 42);
        g_sheet[i].data_off = rd32(h + 44);
        if (g_sheet[i].data_off >= got) { free(buf); return -1; }
    }
    g_file = buf;
    g_file_len = got;
    g_sheets = count;
    return 0;
}

/* ---- a replacement bitmap resource ------------------------------------------ */

typedef struct {                       /* ewextbmp.h XBmpFrameRes, 24 B */
    /* OpqX, OpqY, OpqWidth, OpqHeight: the all-opaque rect; 0 = "none", as in stock frame 0s */
    int opq_x, opq_y, opq_w, opq_h;
    unsigned int pixel1, pixel2;       /* byte offsets into Pixel1 */
} ew_frame;

typedef struct {                       /* ewextbmp.h XBmpRes, 80 B */
    unsigned int magic;                /* EW_MAGIC_NO_BITMAP */
    int format;                        /* 1 = RGBA8888 */
    int frame_w, frame_h;
    int delay, frames;
    const unsigned short *mapping;
    const ew_frame *frame_res;
    const void *pixel1, *pixel2;
    const unsigned int *clut;
    int compressed;
    const char *name;
} ew_bmp;

typedef struct {                       /* the 24-byte XVariant the UI passes to EwLoadResource */
    const void *entries;
    long count;
    long reserved;
} ew_variant;

typedef struct {                       /* one entry of that variant, 16 B */
    int lang;
    int style;
    const void *block;
    int reserved;
} ew_entry;

#define ATLASES 4
static const char *const ATLAS_NAMES[ATLASES] = {
    "MxDisplayPortBFHDFont", "MxDisplayPortBFAutoFont",
    "MxDisplayPortINAVHDFont", "MxDisplayPortINAVAutoFont",
};

typedef struct {
    ew_entry entry;
    ew_variant variant;
    ew_bmp bmp;
    ew_frame frame;
    unsigned short mapping[2];
    unsigned int clut[1];
    int built;
} atlas;

/* One block per loaded file, never freed: the engine keeps the XBmpRes pointer we hand it, so a
 * new file must not overwrite the struct an old object may still point at. */
static const void *g_stock[ATLASES];
static int g_stock_ready;
static atlas *g_at;

static const tg_host *H;
static int g_enabled;
static unsigned g_served;

static void build_atlas(int i) {
    if (g_at[i].built) return;
    g_at[i].built = 1;
    for (int s = 0; s < g_sheets; s++) {
        if (strcmp(g_sheet[s].name, ATLAS_NAMES[i]) != 0) continue;
        ew_bmp *b = &g_at[i].bmp;
        const unsigned char *data = g_file + g_sheet[s].data_off;
        g_at[i].mapping[0] = 0xFFFF;                      /* no virtual frames */
        g_at[i].mapping[1] = 0xFFFF;
        g_at[i].clut[0] = 0;
        memset(&g_at[i].frame, 0, sizeof g_at[i].frame);
        b->magic = 0x626D7064u;
        b->format = 1;                                    /* EW_DRIVER_VARIANT_RGBA8888 */
        b->frame_w = g_sheet[s].frame_w;
        b->frame_h = g_sheet[s].frame_h;
        b->delay = 0;
        b->frames = 1;
        b->mapping = g_at[i].mapping;
        b->frame_res = &g_at[i].frame;
        b->pixel1 = data;
        b->pixel2 = data;
        b->clut = g_at[i].clut;
        b->compressed = 1;                                /* EW LZW, as in stock */
        b->name = ATLAS_NAMES[i];
        g_at[i].entry.lang = 0;
        g_at[i].entry.style = 0;
        g_at[i].entry.block = b;
        g_at[i].entry.reserved = 0;
        g_at[i].variant.entries = &g_at[i].entry;
        g_at[i].variant.count = 1;
        g_at[i].variant.reserved = 0;
        TG_LOG(H, TG_INFO, "serving %s: %ux%u, %u cells of %ux%u", ATLAS_NAMES[i],
               g_sheet[s].frame_w, g_sheet[s].frame_h, g_sheet[s].cols * g_sheet[s].rows,
               g_sheet[s].cell_w, g_sheet[s].cell_h);
        return;
    }
    memset(&g_at[i].bmp, 0, sizeof g_at[i].bmp);          /* no sheet for it: never used */
}

/* ---- the one hook ------------------------------------------------------------ */

__attribute__((visibility("default"))) void *EwLoadResource(const void *res, const void *vmt) {
    static void *(*real)(const void *, const void *);
    static int resolved;
    if (!real) real = (void *(*)(const void *, const void *))dlsym(RTLD_NEXT, "EwLoadResource");
    if (!real) return 0;

    if (g_enabled && res && g_at) {
        if (!g_stock_ready) {
            g_stock_ready = 1;
            for (int i = 0; i < ATLASES; i++) {
                g_stock[i] = dlsym(RTLD_NEXT, ATLAS_NAMES[i]);
                if (!g_stock[i])
                    TG_LOG(H, TG_WARN, "%s not found; that atlas stays DJI's", ATLAS_NAMES[i]);
            }
        }
        for (int i = 0; i < ATLASES; i++) {
            if (!g_stock[i] || g_stock[i] != res) continue;
            build_atlas(i);
            if (g_at[i].built && g_at[i].bmp.name) {
                if (!(++g_served & 15)) TG_LOG(H, TG_INFO, "atlases served: %u", g_served);
                return real(&g_at[i].variant, vmt);
            }
            break;
        }
    }
    return real(res, vmt);
}

/* ---- lifecycle --------------------------------------------------------------- */

static void apply_config(void) {
    char v[64], dir[256], path[300];

    const char *file = NULL;
    if (H->cfg_get(NULL, "font", v, sizeof v) > 0) {
        if (!strcmp(v, "inav")) file = "assets/inav.dpf";
        else if (!strcmp(v, "betaflight")) file = "assets/betaflight.dpf";
        else if (!strcmp(v, "atkinson")) file = "assets/atkinson.dpf";
        else if (!strcmp(v, "uploaded")) file = "osd_fonts.dpf";     /* in the data folder */
    }
    if (!file) {
        g_enabled = 0;
        TG_LOG(H, TG_INFO, "ready: DJI's own OSD atlases (nothing served)");
        return;
    }

    int kind = strcmp(file, "osd_fonts.dpf") == 0 ? TG_PATH_KIND_DATA : TG_PATH_KIND_FILES;
    if (H->path(kind, NULL, dir, sizeof dir) < 0) {
        g_enabled = 0;
        TG_LOG(H, TG_WARN, "no %s folder; DJI's atlases stay",
               kind == TG_PATH_KIND_DATA ? "data" : "files");
        return;
    }
    snprintf(path, sizeof path, "%s/%s", dir, file);
    if (load_file(path) != 0) {
        g_enabled = 0;
        TG_LOG(H, TG_WARN, "%s: not a usable atlas file; DJI's atlases stay", path);
        return;
    }
    atlas *fresh = calloc(ATLASES, sizeof *fresh);       /* what the engine will point at */
    if (!fresh) {
        g_enabled = 0;
        TG_LOG(H, TG_WARN, "out of memory; DJI's atlases stay");
        return;
    }
    /* The previous file and its structs stay allocated: an object built around them may still be
     * drawn (reachable only by changing the setting with an OSD on screen). */
    g_at = fresh;
    g_enabled = 1;
    TG_LOG(H, TG_INFO, "ready: %s, %d sheets", path, g_sheets);
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    apply_config();
    return 0;
}

/* A new choice takes effect the next time the goggles ask for an atlas: on the next OSD session
 * (or a UI reload). Nothing is freed under the engine's feet. */
__attribute__((visibility("default"))) void tg_mod_changed(int what) {
    if (what != TG_CHANGED_CONFIG) return;
    g_enabled = 0;
    apply_config();
}
