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
 * from its own sheet, and passes every other resource through untouched. The renderer still scrolls
 * one cell at a time, so every element keeps its position.
 *
 * A pack is a .dpf file (mods/osd_fonts/gen_dpf.py) holding sheets at exactly the stock sizes in the
 * stock code order. Two settings pick what goes into them, independently:
 *
 *   font   auto | inav | betaflight | clarity | bold | default | large | extra_large | vision |
 *          impact | atkinson | uploaded      - the ASCII cells, 0x20-0x5F
 *   icons  auto | dji | inav | betaflight    - every other cell: units, batteries, arrows, AH
 *
 * `auto` is the canvas's own set: Betaflight's art on the BF canvas, INAV's on the INAV canvas.
 * Every combination is composed here, once per atlas: the ASCII cells come from the text layer, all
 * the others from the icons layer, which is why the two settings do not multiply into files.
 * `icons=dji` takes the symbols from DJI's own atlas at run time, so nothing of DJI's art is
 * redistributed; `font=dji icons=dji` serves nothing at all and leaves the OSD byte-identical.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tg.h"

TG_MOD("osd_fonts");

enum { TEXT_LO = 0x20, TEXT_HI = 0x5F };          /* the ASCII slots of the overlay */
static int is_text(int code) { return code >= TEXT_LO && code <= TEXT_HI; }

/* ---- EW's compressed bitmap stream ------------------------------------------- */

/* GIF-style LZW: 9..12-bit codes, least significant bit first over 32-bit little-endian words,
 * CLEAR 0x100, END 0x101 — and the decoder adds its table entry one code later than a naive
 * encoder, so `ew_pack` tracks the decoder's counter, not its own. Re-encoding a stock satellite
 * frame with it reproduces DJI's own stream byte for byte (gen_dpf.py, same algorithm). */

/* prefix/suffix chain per code: the string is walked back through `prefix`, taking one `suffix`
 * per step; `first` and `len` are what the KwKwK case needs. */
static struct { unsigned short prefix, len; unsigned char suffix, first; } g_dict[4096];

/* write the string of `code` at dst, return its length */
static int dict_write(unsigned char *dst, int code) {
    int n = g_dict[code].len, c = code;
    for (int k = n - 1; k >= 0; k--) {
        if (g_dict[c].prefix == 0xFFFF) { dst[k] = (unsigned char)c; break; }
        dst[k] = g_dict[c].suffix;
        c = g_dict[c].prefix;
    }
    return n;
}

/* Decode `len` stream bytes into exactly `want` bytes. 0 = ok. */
static int ew_unpack(const unsigned char *src, size_t len, unsigned char *dst, size_t want) {
    for (int i = 0; i < 256; i++) {
        g_dict[i].prefix = 0xFFFF;
        g_dict[i].len = 1;
        g_dict[i].suffix = (unsigned char)i;
        g_dict[i].first = (unsigned char)i;
    }
    size_t words = len / 4, bitpos = 0, out = 0;
    int free_code = 0x102, width = 9, prev = -1;

    while (out < want) {
        int c = 0;
        for (int i = 0; i < width; i++, bitpos++) {
            if (bitpos >= words * 32) { c = -1; break; }
            c |= ((src[(bitpos >> 5) * 4 + ((bitpos >> 3) & 3)] >> (bitpos & 7)) & 1) << i;
        }
        if (c < 0 || c == 0x101) break;
        if (c == 0x100) { free_code = 0x102; width = 9; prev = -1; continue; }
        if (c > free_code || (c == free_code && prev < 0)) return -1;
        int n = dict_write(dst + out, (c == free_code) ? prev : c);
        if (c == free_code) {                       /* the KwKwK case: string(prev) + its first */
            dst[out + n] = g_dict[prev].first;
            n++;
        }
        out += (size_t)n;
        if (out > want) return -1;
        if (prev >= 0 && free_code < 4096) {
            g_dict[free_code].prefix = (unsigned short)prev;
            g_dict[free_code].len = (unsigned short)(g_dict[prev].len + 1);
            g_dict[free_code].suffix = dst[out - (size_t)n];   /* first byte just emitted */
            g_dict[free_code].first = g_dict[prev].first;
            free_code++;
            if (free_code == (1 << width) && width < 12) width++;
        }
        prev = c;
    }
    return out == want ? 0 : -1;
}

typedef struct { unsigned char *buf; size_t len, cap, bitpos; } bitwr;

static int bits_put(bitwr *w, int code, int n) {
    if ((w->bitpos + (size_t)n + 7) / 8 + 4 > w->cap) {
        size_t cap = w->cap ? w->cap * 2 : 131072;
        while (cap < (w->bitpos + (size_t)n + 7) / 8 + 4) cap *= 2;
        unsigned char *nb = realloc(w->buf, cap);
        if (!nb) return -1;
        memset(nb + w->cap, 0, cap - w->cap);
        w->buf = nb;
        w->cap = cap;
    }
    for (int i = 0; i < n; i++, w->bitpos++)
        if ((code >> i) & 1) w->buf[w->bitpos >> 3] |= (unsigned char)(1u << (w->bitpos & 7));
    return 0;
}

/* Encode `len` bytes of coverage into a malloc'd stream (word padded), *out_len set. */
static unsigned char *ew_pack(const unsigned char *src, size_t len, size_t *out_len) {
    enum { HASH = 1 << 14 };
    static unsigned int hkey[HASH];
    static unsigned short hval[HASH];
    memset(hkey, 0, sizeof hkey);

    bitwr w = { 0, 0, 0, 0 };
    /* `emitted`: the decoder only starts adding table entries from the second code after a
     * CLEAR, so the first emit after one must not advance its counter (that off-by-one is what
     * makes a naive encoder produce a stream the decoder rejects) */
    int width = 9, dec_free = 0x102, nxt = 0x102, cur = -1, emitted = 0;
    int bad = 0;

    if (bits_put(&w, 0x100, width) < 0) return NULL;    /* CLEAR */
    for (size_t i = 0; i < len && !bad; i++) {
        unsigned char byte = src[i];
        if (cur < 0) { cur = byte; continue; }
        unsigned int key = ((unsigned int)cur << 8 | byte) + 1;
        unsigned int slot = (key * 2654435761u) & (HASH - 1);
        int found = 0;
        while (hkey[slot]) {
            if (hkey[slot] == key) { cur = hval[slot]; found = 1; break; }
            slot = (slot + 1) & (HASH - 1);
        }
        if (found) continue;
        if (bits_put(&w, cur, width) < 0) { bad = 1; break; }
        if (emitted && dec_free < 4096) {
            dec_free++;
            if (dec_free == (1 << width) && width < 12) width++;
        }
        emitted = 1;
        if (nxt < 4096) {
            hkey[slot] = key;
            hval[slot] = (unsigned short)nxt;
            nxt++;
        } else {                                        /* full: reset, as the decoder expects */
            if (bits_put(&w, 0x100, width) < 0) { bad = 1; break; }
            memset(hkey, 0, sizeof hkey);
            nxt = 0x102;
            width = 9;
            dec_free = 0x102;
            emitted = 0;
        }
        cur = byte;
    }
    if (bad) { free(w.buf); return NULL; }
    if (cur >= 0 && bits_put(&w, cur, width) < 0) { free(w.buf); return NULL; }
    if (cur >= 0 && emitted && dec_free < 4096) dec_free++;   /* same bookkeeping as above */
    if (bits_put(&w, 0x101, width) < 0) { free(w.buf); return NULL; }   /* END */
    *out_len = ((w.bitpos + 31) / 32) * 4;              /* the decoder reads 32-bit words */
    memset(w.buf + (w.bitpos + 7) / 8, 0, *out_len - (w.bitpos + 7) / 8);
    return w.buf;
}

/* ---- packs on disk ------------------------------------------------------------ */

/* DPF1, u16 version, u16 count, then per sheet a 64-byte header:
 *   char name[32]; u16 cell_w, cell_h, frame_w, frame_h, cols, rows; u32 data_off */
enum { DPF_HEADER = 64, DPF_MAX_SHEETS = 8, MAX_PACKS = 32 };

typedef struct {
    char name[32];
    unsigned short cell_w, cell_h, frame_w, frame_h, cols, rows;
    unsigned int off;
    size_t end;
} dsheet;

typedef struct {
    char path[384];
    unsigned char *file;
    size_t len;
    int count;
    dsheet s[DPF_MAX_SHEETS];
} dpack;

static unsigned short rd16(const unsigned char *p) { return (unsigned short)(p[0] | (p[1] << 8)); }
static unsigned int rd32(const unsigned char *p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) |
           ((unsigned int)p[3] << 24);
}

static dpack *g_pack[MAX_PACKS];        /* never freed: the engine may still read them */
static int g_npack;
static long long g_epoch;               /* bumped on every settings change */

static dpack *pack_load(const char *path) {
    for (int i = 0; i < g_npack; i++)
        if (!strcmp(g_pack[i]->path, path)) return g_pack[i];
    if (g_npack >= MAX_PACKS) return NULL;

    struct stat st;
    if (stat(path, &st) != 0 || st.st_size < 8 + DPF_HEADER) return NULL;
    unsigned char *buf = malloc((size_t)st.st_size);
    if (!buf) return NULL;
    int fd = open(path, O_RDONLY);
    if (fd < 0) { free(buf); return NULL; }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got != (size_t)st.st_size || memcmp(buf, "DPF1", 4) != 0 || rd16(buf + 4) != 1) {
        free(buf);
        return NULL;
    }
    int count = rd16(buf + 6);
    if (count < 1 || count > DPF_MAX_SHEETS || 8 + (size_t)DPF_HEADER * count > got) {
        free(buf);
        return NULL;
    }
    dpack *p = calloc(1, sizeof *p);
    if (!p) { free(buf); return NULL; }
    snprintf(p->path, sizeof p->path, "%s", path);
    p->file = buf;
    p->len = got;
    p->count = count;
    for (int i = 0; i < count; i++) {
        const unsigned char *h = buf + 8 + (size_t)DPF_HEADER * i;
        dsheet *s = &p->s[i];
        memcpy(s->name, h, 32);
        s->name[31] = 0;
        s->cell_w = rd16(h + 32);
        s->cell_h = rd16(h + 34);
        s->frame_w = rd16(h + 36);
        s->frame_h = rd16(h + 38);
        s->cols = rd16(h + 40);
        s->rows = rd16(h + 42);
        s->off = rd32(h + 44);
        s->end = (i + 1 < count) ? rd32(buf + 8 + (size_t)DPF_HEADER * (i + 1) + 44) : got;
        if (s->off >= got || s->end > got || s->end <= s->off) {
            free(buf);
            free(p);
            return NULL;
        }
    }
    g_pack[g_npack++] = p;
    return p;
}

static dsheet *pack_sheet(dpack *p, const char *name) {
    for (int i = 0; i < p->count; i++)
        if (!strcmp(p->s[i].name, name)) return &p->s[i];
    return NULL;
}

/* ---- what we hand the engine -------------------------------------------------- */

typedef struct {                        /* ewextbmp.h XBmpFrameRes, 24 B */
    int opq_x, opq_y, opq_w, opq_h;
    unsigned int pixel1, pixel2;
} ew_frame;

typedef struct {                        /* ewextbmp.h XBmpRes, 80 B */
    unsigned int magic;
    int format;                         /* 1 = RGBA8888, straight alpha */
    int frame_w, frame_h;
    int delay, frames;
    const unsigned short *mapping;
    const ew_frame *frame_res;
    const void *pixel1, *pixel2;
    const unsigned int *clut;
    int compressed;
    const char *name;
} ew_bmp;

typedef struct {                        /* the 24-byte XVariant the UI passes to EwLoadResource */
    const void *entries;
    long count;
    long reserved;
} ew_variant;

typedef struct {                        /* one entry of that variant, 16 B */
    int lang, style;
    const void *block;
    int reserved;
} ew_entry;

#define ATLASES 4
static const char *const ATLAS_NAMES[ATLASES] = {
    "MxDisplayPortBFHDFont", "MxDisplayPortBFAutoFont",
    "MxDisplayPortINAVHDFont", "MxDisplayPortINAVAutoFont",
};
enum { CANVAS_BF = 0, CANVAS_INAV = 1 };

typedef struct {
    ew_entry entry;
    ew_variant variant;
    ew_bmp bmp;
    ew_frame frame;
    unsigned short mapping[2];
    unsigned int clut[1];
    unsigned char *stream;              /* the composed sheet, ours to keep */
    int built;
    long long epoch;
} atlas;

static atlas *g_at;                     /* ATLASES, one set per settings change */
static const void *g_stock[ATLASES];    /* the stock descriptors, for identity */
static int g_stock_ready;

static struct {                         /* the resolved layers, per canvas */
    dpack *text;
    dpack *icons;                       /* NULL = DJI's own symbol art */
} g_side[2];

static const tg_host *H;
static const tg_display_api *g_display;   /* core.display, for ui_post */
static void *g_view;                      /* the DisplayPort view, as of its last config change */
static int g_enabled;
static unsigned g_served;

static int canvas_of(const char *sheet) { return strstr(sheet, "INAV") ? CANVAS_INAV : CANVAS_BF; }

/* resolve DJI's four atlas descriptors once (their symbols are GLOBAL DEFAULT, so dlsym sees
 * them); we compare them by address to recognise the atlases the UI asks for */
static void stock_resolve(void) {
    if (g_stock_ready) return;
    g_stock_ready = 1;
    for (int k = 0; k < ATLASES; k++) {
        g_stock[k] = dlsym(RTLD_NEXT, ATLAS_NAMES[k]);
        if (!g_stock[k]) TG_LOG(H, TG_WARN, "%s not found; that atlas stays DJI's", ATLAS_NAMES[k]);
    }
}

static const ew_bmp *stock_bmp_at(int i) {
    const void *desc = g_stock[i];
    if (!desc) return NULL;
    const ew_variant *v = desc;
    const ew_entry *e = v->entries;
    return e ? e->block : NULL;
}

/* DJI's own sheet as a layer: nothing of its art is stored, it is read out of the atlas the
 * goggles already have in memory. Its geometry comes from the XBmpRes (16 columns, 10 or 32 rows). */
static unsigned char *stock_pixels(int i, dsheet *s) {
    const ew_bmp *b = stock_bmp_at(i);
    if (!b || !b->pixel1 || b->frames < 1 || !b->frame_res || !b->frame_w || !b->frame_h) return NULL;
    int rows = strstr(ATLAS_NAMES[i], "INAV") ? 32 : 10;
    memset(s, 0, sizeof *s);
    snprintf(s->name, sizeof s->name, "%s", ATLAS_NAMES[i]);
    s->cols = 16;
    s->rows = (unsigned short)rows;
    s->cell_w = (unsigned short)(b->frame_w / 16);
    s->cell_h = (unsigned short)(b->frame_h / rows);
    s->frame_w = (unsigned short)b->frame_w;
    s->frame_h = (unsigned short)b->frame_h;
    size_t bytes = (size_t)b->frame_w * b->frame_h * 4;
    unsigned char *px = malloc(bytes);
    if (!px) return NULL;
    if (ew_unpack((const unsigned char *)b->pixel1 + b->frame_res[0].pixel1, bytes, px, bytes) != 0) {
        free(px);
        return NULL;
    }
    return px;
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* A text layer carries only the two BF sheets: the ASCII cells are the same on both canvases, so
 * the INAV descriptors fall back to the sheet of their cell size. */
static dsheet *find_sheet(dpack *p, const char *name, int fallback) {
    dsheet *s = pack_sheet(p, name);
    if (s || !fallback) return s;
    return pack_sheet(p, strstr(name, "Auto") ? "MxDisplayPortBFAutoFont" : "MxDisplayPortBFHDFont");
}

/* Decode one sheet of a pack into a fresh RGBA buffer (malloc'd), or NULL. */
static unsigned char *sheet_pixels(dpack *p, const char *name, dsheet **out, int fallback) {
    dsheet *s = find_sheet(p, name, fallback);
    if (!s || !s->frame_w || !s->frame_h) return NULL;
    size_t bytes = (size_t)s->frame_w * s->frame_h * 4;
    unsigned char *px = malloc(bytes);
    if (!px) return NULL;
    if (ew_unpack(p->file + s->off, s->end - s->off, px, bytes) != 0) {
        free(px);
        return NULL;
    }
    if (out) *out = s;
    return px;
}

/* ASCII cells from `text` (a sparse 4-row sheet, codes 0x20-0x5F), everything else from `icons` */
static void compose(unsigned char *dst, const unsigned char *text, const dsheet *ts,
                    const unsigned char *icons, const dsheet *s) {
    size_t row = (size_t)s->frame_w * 4, cell = (size_t)s->cell_w * 4;
    size_t trow = (size_t)ts->frame_w * 4;
    int sparse = ts->rows == 4;                 /* see gen_dpf.py: text layers are 4 rows */
    for (int code = 0; code < s->cols * s->rows; code++) {
        int tx = code, ty = code / 16;
        if (is_text(code) && sparse) {
            tx = code - TEXT_LO;
            ty = tx / 16;
        }
        const unsigned char *src = is_text(code) ? text : icons;
        size_t src_row = is_text(code) ? trow : row;
        size_t src_x = (size_t)(tx % 16) * cell;
        size_t src_y = (size_t)ty * s->cell_h;
        size_t xoff = (size_t)(code % 16) * cell;
        size_t y0 = (size_t)(code / 16) * s->cell_h;
        for (int y = 0; y < s->cell_h; y++)
            memcpy(dst + (y0 + (size_t)y) * row + xoff,
                   src + (src_y + (size_t)y) * src_row + src_x, cell);
    }
}

static void build_atlas(int i) {
    if (g_at[i].built) return;
    g_at[i].built = 1;

    const char *name = ATLAS_NAMES[i];
    int canvas = canvas_of(name);
    dpack *text_pack = g_side[canvas].text;
    dpack *icon_pack = g_side[canvas].icons;
    if (!text_pack && !icon_pack) return;

    long long t0 = now_ms();
    dsheet *ts = NULL, stock_shape;
    unsigned char *text = NULL;
    const char *text_from = "DJI's";
    if (text_pack) {
        text = sheet_pixels(text_pack, name, &ts, 1);
        text_from = text_pack->path;
        if (!text) {
            TG_LOG(H, TG_WARN, "%s: no text layer in %s", name, text_pack->path);
            return;
        }
    } else {
        text = stock_pixels(i, &stock_shape);
        ts = &stock_shape;
        if (!text) {
            TG_LOG(H, TG_WARN, "%s: DJI's own typeface unreadable", name);
            return;
        }
    }

    unsigned char *icons = NULL;
    const char *icons_from = "DJI's symbols";
    if (icon_pack) {
        icons = sheet_pixels(icon_pack, name, NULL, 0);
        icons_from = icon_pack->path;
        if (!icons) TG_LOG(H, TG_WARN, "%s: no icons layer in %s; text only", name, icon_pack->path);
    } else if (!stock_shape.frame_w) {
        icons = stock_pixels(i, &stock_shape);
        if (!icons) TG_LOG(H, TG_WARN, "%s: DJI's own symbols unreadable; text only", name);
    } else {
        icons = stock_pixels(i, &stock_shape);   /* text already came from it; decode again */
        icons_from = "DJI's symbols";
    }

    dsheet *s = ts;
    size_t bytes = (size_t)s->frame_w * s->frame_h * 4;
    unsigned char *rgba = malloc(bytes);
    size_t stream_len = 0;
    unsigned char *stream = NULL;
    if (rgba) {
        if (icons) compose(rgba, text, ts, icons, s);
        else memcpy(rgba, text, bytes);
        stream = ew_pack(rgba, bytes, &stream_len);
        free(rgba);
    }
    if (stream) {
        ew_bmp *bm = &g_at[i].bmp;
        g_at[i].stream = stream;
        g_at[i].mapping[0] = g_at[i].mapping[1] = 0xFFFF;
        g_at[i].clut[0] = 0;
        memset(&g_at[i].frame, 0, sizeof g_at[i].frame);
        bm->magic = 0x626D7064u;
        bm->format = 1;
        bm->frame_w = s->frame_w;
        bm->frame_h = s->frame_h;
        bm->frames = 1;
        bm->mapping = g_at[i].mapping;
        bm->frame_res = &g_at[i].frame;
        bm->pixel1 = stream;
        bm->pixel2 = stream;
        bm->clut = g_at[i].clut;
        bm->compressed = 1;
        bm->name = name;
        g_at[i].entry.lang = 0;
        g_at[i].entry.style = 0;
        g_at[i].entry.block = bm;
        g_at[i].entry.reserved = 0;
        g_at[i].variant.entries = &g_at[i].entry;
        g_at[i].variant.count = 1;
        g_at[i].variant.reserved = 0;
        g_at[i].epoch = g_epoch;
        TG_LOG(H, TG_INFO, "%s: %ux%u, %u B stream from %s + %s in %lld ms", name, s->frame_w,
               s->frame_h, (unsigned)stream_len, text_from, icons_from, now_ms() - t0);
    } else {
        TG_LOG(H, TG_WARN, "%s: could not compose (out of memory?)", name);
    }
    free(text);
    free(icons);
}

/* ---- the one hook ------------------------------------------------------------- */

__attribute__((visibility("default"))) void *EwLoadResource(const void *res, const void *vmt) {
    static void *(*real)(const void *, const void *);
    if (!real) real = (void *(*)(const void *, const void *))dlsym(RTLD_NEXT, "EwLoadResource");
    if (!real) return 0;

    if (g_enabled && res && g_at) {
        stock_resolve();
        for (int i = 0; i < ATLASES; i++) {
            if (!g_stock[i] || g_stock[i] != res) continue;
            if (g_at[i].epoch != g_epoch) g_at[i].built = 0;    /* settings changed since */
            build_atlas(i);
            if (g_at[i].built && g_at[i].stream) {
                if (!(++g_served & 7)) TG_LOG(H, TG_INFO, "atlases served: %u", g_served);
                return real(&g_at[i].variant, vmt);
            }
            break;
        }
    }
    return real(res, vmt);
}

/* The view is the only thing that knows which atlas is active, and it re-reads it through
 * DuDisplayPortView_setConfig - which its own change handler calls. We never need to create one:
 * the UI calls the handler on every config change, so this wrapper just remembers the instance. */
__attribute__((visibility("default"))) void DuDisplayPortView_onConfigChanged(void *view) {
    static void (*real)(void *);
    if (!real) real = (void (*)(void *))dlsym(RTLD_NEXT, "DuDisplayPortView_onConfigChanged");
    __atomic_store_n(&g_view, view, __ATOMIC_RELEASE);
    if (real) real(view);
}

/* on the UI thread (EwLoadResource and every Embedded Wizard call must stay there): ask the view to
 * re-read its atlas, which now answers with the new pack - a new XBmpRes, so the resource cache
 * misses and the frames are decoded again instead of being served from the old surfaces */
static void reload_on_ui(void *arg) {
    (void)arg;
    void *view = __atomic_load_n(&g_view, __ATOMIC_ACQUIRE);
    void (*real)(void *) = (void (*)(void *))dlsym(RTLD_NEXT, "DuDisplayPortView_onConfigChanged");
    if (view && real) real(view);
}

/* ---- settings ------------------------------------------------------------------ */

static const char *const NATIVE[2] = { "betaflight", "inav" };

static dpack *resolve(const char *kind, const char *value, int canvas, const char *files,
                      const char *data) {
    const char *pick = !strcmp(value, "auto") ? NATIVE[canvas] : value;
    char path[512];
    if (!strcmp(pick, "uploaded")) {
        if (!data) {
            TG_LOG(H, TG_WARN, "font=uploaded but there is no data folder");
            return NULL;
        }
        snprintf(path, sizeof path, "%s/osd_fonts.dpf", data);
    } else {
        if (!files) return NULL;
        snprintf(path, sizeof path, "%s/assets/%s-%s.dpf", files, kind, pick);
    }
    dpack *p = pack_load(path);
    if (!p) TG_LOG(H, TG_WARN, "%s: not a usable pack", path);
    return p;
}

static void apply_config(void) {
    char font[64] = "auto", icons[64] = "auto", files[256], data[256];

    H->cfg_get(NULL, "font", font, sizeof font);
    H->cfg_get(NULL, "icons", icons, sizeof icons);
    g_epoch++;
    g_enabled = 0;
    for (int c = 0; c < 2; c++) g_side[c].text = g_side[c].icons = NULL;

    int have_files = H->path(TG_PATH_KIND_FILES, NULL, files, sizeof files) >= 0;
    int have_data = H->path(TG_PATH_KIND_DATA, NULL, data, sizeof data) >= 0;

    if (!strcmp(font, "dji") && !strcmp(icons, "dji")) {
        TG_LOG(H, TG_INFO, "ready: DJI's own OSD atlases (nothing served)");
        return;
    }
    for (int c = 0; c < 2; c++) {
        g_side[c].text = !strcmp(font, "dji") ? NULL
                       : resolve("text", font, c, have_files ? files : NULL, have_data ? data : NULL);
        g_side[c].icons = !strcmp(icons, "dji") ? NULL
                        : resolve("icons", icons, c, have_files ? files : NULL, NULL);
    }
    if (!g_side[0].text && !g_side[0].icons && !g_side[1].text && !g_side[1].icons) {
        TG_LOG(H, TG_WARN, "nothing to serve; DJI's atlases stay");
        return;
    }
    atlas *fresh = calloc(ATLASES, sizeof *fresh);
    if (!fresh) {
        TG_LOG(H, TG_WARN, "out of memory; DJI's atlases stay");
        return;
    }
    /* the previous structs stay allocated: an object built around them may still be drawn */
    g_at = fresh;
    g_enabled = 1;
    for (int c = 0; c < 2; c++)
        TG_LOG(H, TG_INFO, "ready: %s canvas: text %s, icons %s",
               c == CANVAS_BF ? "BF" : "INAV",
               g_side[c].text ? g_side[c].text->path : "-",
               g_side[c].icons ? g_side[c].icons->path : "DJI's");
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    g_display = H->service_get(TG_SERVICE_DISPLAY, 2);
    apply_config();
    return 0;
}

/* Live: no UI restart, and the overlay changes on the next frame - the mod hands the view a new
 * atlas (see reload_on_ui). Until the view has been seen once, the change lands with the next OSD
 * session instead. */
__attribute__((visibility("default"))) void tg_mod_changed(int what) {
    if (!(what & (TG_CHANGED_CONFIG | TG_CHANGED_DATA))) return;
    apply_config();
    if (!g_enabled) return;
    if (!g_display || g_display->ui_post(reload_on_ui, NULL) < 0 ||
        !__atomic_load_n(&g_view, __ATOMIC_ACQUIRE))
        TG_LOG(H, TG_INFO, "the overlay picks this up with the next OSD session");
}
