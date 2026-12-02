/*
 * Minimal jconfig.h for linking against the goggles' /system/lib64/libjpeg.so
 * (libjpeg-turbo). These flags correspond to libjpeg-turbo 3.x built with the
 * standard set; HAVE_PROTOTYPES and HAVE_UNSIGNED_CHAR/SHORT etc. have been
 * stable since libjpeg 6b (1998), so these settings cover any libjpeg-turbo
 * build that advertises API v62 (which is what libjpeg has used since v6b).
 *
 * We do NOT bundle libjpeg; we link dynamically against the device's own
 * copy, and the struct layouts we touch (jpeg_compress_struct,
 * jpeg_error_mgr) are part of the stable public ABI.
 *
 * Headers: BSD / IJG License (compatible with AGPL-3.0-or-later).
 */
#ifndef JCONFIG_H
#define JCONFIG_H

/* The on-device /system/lib64/libjpeg.so exposes the v6b (62) ABI, even
 * though it's actually libjpeg-turbo under the hood. The struct layouts
 * match v62, so we pin that version and use libjpeg-turbo 1.5.3-era
 * headers (same ABI, with the JCS_EXT_BGRA extension). */
#define JPEG_LIB_VERSION 62

#define LIBJPEG_TURBO_VERSION 1.5.3
#define LIBJPEG_TURBO_VERSION_NUMBER 1005003

#define C_ARITH_CODING_SUPPORTED 1
#define D_ARITH_CODING_SUPPORTED 1

#define MEM_SRCDST_SUPPORTED 1

#define WITH_SIMD 1

#define BITS_IN_JSAMPLE 8

#define HAVE_PROTOTYPES 1
#define HAVE_UNSIGNED_CHAR 1
#define HAVE_UNSIGNED_SHORT 1
#undef HAVE_LOCALE_H
#define HAVE_STDDEF_H 1
#define HAVE_STDLIB_H 1
#define NEED_SYS_TYPES_H 1
#undef NEED_BSD_STRINGS
#undef INCOMPLETE_TYPES_BROKEN
#undef RIGHT_SHIFT_IS_UNSIGNED

#endif /* JCONFIG_H */
