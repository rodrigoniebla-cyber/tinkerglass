// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * mjpeg.c — compress each BGRA frame to JPEG using the device's own
 * /system/lib64/libjpeg.so (libjpeg-turbo). We don't link against it;
 * mods may only DT_NEEDED a small allowlist (libc/libdl/libm/liblog), so
 * we dlopen libjpeg at runtime and resolve the small set of API
 * functions we use. The vendored headers under third_party/libjpeg
 * (IJG / BSD license, compatible with AGPL) give us the real struct
 * layouts.
 *
 * Why JPEG rather than H.264? Hardware H.264 on these goggles is behind
 * the Verisilicon VC8000E API (lib_vc_encoder.so), which depends on a
 * 1300-line proprietary header and build-flag-sensitive ABI. JPEG gets
 * 40-80x compression on screen content (1080p BGRA ~8.3MiB -> ~100-200KB
 * JPEG), which fits 1080p30 under USB 2.0 (~6 MB/s) and 1080p60 within
 * range (~12 MB/s). libjpeg-turbo on ARM encodes 1080p in ~8-15 ms
 * single-threaded, well inside one CPU core.
 */
#include <dlfcn.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "third_party/libjpeg/jpeglib.h"
#include "bridge.h"

/* Resolved libjpeg function pointers. */
static struct {
    void *h;
    struct jpeg_error_mgr *(*std_error)(struct jpeg_error_mgr *err);
    void   (*CreateCompress)(j_compress_ptr cinfo, int version, size_t structsize);
    void   (*destroy_compress)(j_compress_ptr cinfo);
    void   (*mem_dest)(j_compress_ptr cinfo, unsigned char **outbuffer, unsigned long *outsize);
    void   (*set_defaults)(j_compress_ptr cinfo);
    void   (*set_quality)(j_compress_ptr cinfo, int quality, boolean force_baseline);
    void   (*start_compress)(j_compress_ptr cinfo, boolean write_all_tables);
    JDIMENSION (*write_scanlines)(j_compress_ptr cinfo, JSAMPARRAY scanlines, JDIMENSION num_lines);
    void   (*finish_compress)(j_compress_ptr cinfo);
    int    quality;
    int    bgra_native;   /* 1 if libjpeg-turbo accepts JCS_EXT_BGRA */
    int    turbo;         /* 1 if the loaded library is libjpeg-turbo */
} g_jp;

struct err_wrap {
    struct jpeg_error_mgr pub;
    jmp_buf on_error;
};

static void err_exit(j_common_ptr cinfo) {
    struct err_wrap *w = (struct err_wrap *)cinfo->err;
    char msg[JMSG_LENGTH_MAX];
    (*cinfo->err->format_message)(cinfo, msg);
    vlog("mjpeg: libjpeg: %s", msg);
    longjmp(w->on_error, 1);
}

int mjpeg_available(void) { return g_jp.h != NULL; }

int mjpeg_init(int quality) {
    if (!g_jp.h) {
        g_jp.h = dlopen("libjpeg.so", RTLD_NOW | RTLD_LOCAL);
        if (!g_jp.h) { vlog("mjpeg: dlopen libjpeg.so: %s", dlerror()); return -1; }
        #define L(dst, name) do { \
            g_jp.dst = (__typeof__(g_jp.dst))dlsym(g_jp.h, #name); \
            if (!g_jp.dst) { vlog("mjpeg: dlsym %s failed", #name); dlclose(g_jp.h); g_jp.h = NULL; return -1; } \
        } while (0)
        L(std_error,        jpeg_std_error);
        L(CreateCompress,   jpeg_CreateCompress);
        L(destroy_compress, jpeg_destroy_compress);
        L(mem_dest,         jpeg_mem_dest);
        L(set_defaults,     jpeg_set_defaults);
        L(set_quality,      jpeg_set_quality);
        L(start_compress,   jpeg_start_compress);
        L(write_scanlines,  jpeg_write_scanlines);
        L(finish_compress,  jpeg_finish_compress);
        #undef L
        /* libjpeg-turbo exposes jsimd_* and/or tjCompress2; stock IJG libjpeg
         * does not. If turbo, JCS_EXT_BGRA is a valid input color space. */
        g_jp.turbo = dlsym(g_jp.h, "jsimd_can_rgb_ycc") != NULL
                  || dlsym(g_jp.h, "tjCompress2") != NULL;
        g_jp.bgra_native = g_jp.turbo;
    }
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    g_jp.quality = quality;
    vlog("mjpeg: libjpeg ready (turbo=%d), quality=%d, bgra_native=%d",
         g_jp.turbo, g_jp.quality, g_jp.bgra_native);
    return 0;
}

void mjpeg_shutdown(void) {
    if (g_jp.h) { dlclose(g_jp.h); }
    memset(&g_jp, 0, sizeof g_jp);
}

static inline void bgra_row_to_rgb(const uint8_t *src, uint8_t *dst, int w) {
    /* BGRA bytes in memory on little-endian: B at +0, G at +1, R at +2, A at +3. */
    for (int i = 0; i < w; i++) {
        dst[3*i + 0] = src[4*i + 2];   /* R */
        dst[3*i + 1] = src[4*i + 1];   /* G */
        dst[3*i + 2] = src[4*i + 0];   /* B */
    }
}

int mjpeg_encode_bgra(const uint8_t *bgra, int w, int h,
                      uint8_t **out, size_t *out_len) {
    if (!g_jp.h) { vlog("mjpeg: not initialised"); return -1; }
    if (!bgra || w <= 0 || h <= 0 || !out || !out_len) return -1;

    struct jpeg_compress_struct cinfo;
    struct err_wrap err;
    unsigned char *jpeg_buf = NULL;
    unsigned long  jpeg_size = 0;
    uint8_t *row_rgb = NULL;

    memset(&err, 0, sizeof err);
    cinfo.err = g_jp.std_error(&err.pub);
    err.pub.error_exit = err_exit;

    if (setjmp(err.on_error) != 0) {
        g_jp.destroy_compress(&cinfo);
        if (row_rgb) free(row_rgb);
        if (jpeg_buf) free(jpeg_buf);
        return -1;
    }

    g_jp.CreateCompress(&cinfo, JPEG_LIB_VERSION, sizeof(struct jpeg_compress_struct));
    g_jp.mem_dest(&cinfo, &jpeg_buf, &jpeg_size);

    cinfo.image_width  = (JDIMENSION)w;
    cinfo.image_height = (JDIMENSION)h;

    if (g_jp.bgra_native) {
        cinfo.input_components = 4;
        cinfo.in_color_space = JCS_EXT_BGRA;
        g_jp.set_defaults(&cinfo);
    } else {
        cinfo.input_components = 3;
        cinfo.in_color_space = JCS_RGB;
        g_jp.set_defaults(&cinfo);
        row_rgb = (uint8_t *)malloc((size_t)w * 3);
        if (!row_rgb) {
            g_jp.destroy_compress(&cinfo);
            if (jpeg_buf) free(jpeg_buf);
            return -1;
        }
    }
    g_jp.set_quality(&cinfo, g_jp.quality, TRUE);
    g_jp.start_compress(&cinfo, TRUE);

    const int stride = w * 4;
    JSAMPROW rows[1];
    for (int y = 0; y < h; y++) {
        if (g_jp.bgra_native) {
            rows[0] = (JSAMPROW)(bgra + (size_t)y * stride);
        } else {
            bgra_row_to_rgb(bgra + (size_t)y * stride, row_rgb, w);
            rows[0] = row_rgb;
        }
        JDIMENSION done = g_jp.write_scanlines(&cinfo, rows, 1);
        if (done != 1) {
            vlog("mjpeg: write_scanlines returned %u at y=%d", (unsigned)done, y);
            g_jp.finish_compress(&cinfo);
            g_jp.destroy_compress(&cinfo);
            if (row_rgb) free(row_rgb);
            if (jpeg_buf) free(jpeg_buf);
            return -1;
        }
    }

    g_jp.finish_compress(&cinfo);
    g_jp.destroy_compress(&cinfo);
    if (row_rgb) free(row_rgb);

    *out = jpeg_buf;
    *out_len = (size_t)jpeg_size;
    return 0;
}
