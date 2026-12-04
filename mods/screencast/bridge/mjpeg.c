// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * mjpeg.c — compress each BGRA frame to JPEG using a NEON-accelerated
 * libjpeg-turbo statically linked into this mod (bundled under
 * third_party/libjpeg/prebuilt/aarch64/libjpeg.a, built from
 * libjpeg-turbo 3.0.4, BSD/IJG licenses — both AGPL-compatible).
 *
 * Why not the on-device /system/lib64/libjpeg.so? It's stock IJG, no
 * SIMD, and 1080p encode runs at ~300 ms/frame (3 fps). libjpeg-turbo
 * with NEON gets 1080p down to ~10-20 ms, enough for 30-60 fps. Mod
 * binaries are also limited to DT_NEEDED on libc/libdl/libm/liblog, so
 * the earlier dlopen path was the only way to use the system lib; the
 * static-link path here is both faster and simpler.
 *
 * Why not the Verisilicon VC8000E hardware encoder (lib_vc_encoder.so)?
 * That requires a cleanroom reimplementation of a 1300-line proprietary
 * API with build-flag-sensitive ABI; realistic multi-session work.
 * libjpeg-turbo gives us a working 1080p path tonight.
 */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "third_party/libjpeg/jpeglib.h"
#include "bridge.h"

static int g_quality = 85;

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

int mjpeg_available(void) { return 1; }

int mjpeg_init(int quality) {
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    g_quality = quality;
    vlog("mjpeg: libjpeg-turbo 3.0.4 (static, NEON), quality=%d, BGRA native", g_quality);
    return 0;
}

void mjpeg_shutdown(void) { /* nothing to do */ }

int mjpeg_encode_bgra(const uint8_t *bgra, int w, int h,
                      uint8_t **out, size_t *out_len) {
    if (!bgra || w <= 0 || h <= 0 || !out || !out_len) return -1;

    struct jpeg_compress_struct cinfo;
    struct err_wrap err;
    unsigned char *jpeg_buf = NULL;
    unsigned long  jpeg_size = 0;

    memset(&err, 0, sizeof err);
    cinfo.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = err_exit;

    if (setjmp(err.on_error) != 0) {
        jpeg_destroy_compress(&cinfo);
        if (jpeg_buf) free(jpeg_buf);
        return -1;
    }

    jpeg_create_compress(&cinfo);
    jpeg_mem_dest(&cinfo, &jpeg_buf, &jpeg_size);

    cinfo.image_width      = (JDIMENSION)w;
    cinfo.image_height     = (JDIMENSION)h;
    cinfo.input_components = 4;
    cinfo.in_color_space   = JCS_EXT_BGRA;
    jpeg_set_defaults(&cinfo);
    /* IFAST DCT: ~30% faster than ISLOW on NEON, visually identical at q>=50
     * (ISLOW is required only for very-low-quality JPEG). JDCT_FLOAT is a
     * trap on ARM — it drops out of NEON. */
    cinfo.dct_method = JDCT_IFAST;
    jpeg_set_quality(&cinfo, g_quality, TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    const int stride = w * 4;
    JSAMPROW rows[1];
    for (int y = 0; y < h; y++) {
        rows[0] = (JSAMPROW)(bgra + (size_t)y * stride);
        JDIMENSION done = jpeg_write_scanlines(&cinfo, rows, 1);
        if (done != 1) {
            vlog("mjpeg: write_scanlines returned %u at y=%d", (unsigned)done, y);
            jpeg_finish_compress(&cinfo);
            jpeg_destroy_compress(&cinfo);
            if (jpeg_buf) free(jpeg_buf);
            return -1;
        }
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    *out = jpeg_buf;
    *out_len = (size_t)jpeg_size;
    return 0;
}
