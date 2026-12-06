/*
 * font_engine interposer — scaffold.
 *
 * STATUS: not yet wired to a real DJI symbol.
 *
 * The plan is to LD_PRELOAD-override the function the goggles' UI calls to
 * look up a glyph bitmap from the baked-in atlas, and return a glyph from
 * our own atlas instead. The data side (font_engine.c) already maps the
 * chosen atlas into memory and exposes it via `fe_current_atlas()`; what's
 * missing is the *name* of DJI's lookup function and its exact signature.
 * `font_probe` on hardware is what identifies it (see docs/next-session.md).
 *
 * Until then, this file ships the shape of the override so the plumbing is
 * reviewed and built, but the symbol name is a placeholder that collides
 * with nothing in `dji_glasses`. When probe output names the real function:
 *
 *   1. Rename `fe_placeholder_glyph_lookup` to the real symbol; adjust the
 *      argument and return types to match.
 *   2. Have `font_engine.c` read the new `interposer` config key and call
 *      `fe_interposer_set_enabled()` from `reload()` / `tg_mod_changed()`.
 *   3. Keep the fallback-to-stock path below unchanged — it's the safety
 *      valve for when atlases disagree in layout.
 *
 * Interposer hygiene (per AGENTS.md "Traps"):
 *   - No constructors; initialisation is lazy.
 *   - Resolve the real function via `dlsym(RTLD_NEXT, ...)` to stay cheap in
 *     child processes that inherit LD_PRELOAD without being initialised.
 *   - Short, lock-free hot path: `fe_current_atlas()` is already lock-free
 *     from the caller's perspective (it copies pointer+size under a very
 *     brief lock in font_engine.c), so it's safe to call on a UI thread.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

/* From font_engine.c — the mod's data-side loader exposes this: returns the
 * mmap'd atlas pointer (NULL for stock) and writes its size into *out_size. */
extern const void *fe_current_atlas(size_t *out_size);

/* Runtime toggle. `font_engine.c` flips this from the `interposer` config
 * key (declared in mod.json, not yet read). When false — or when no atlas
 * is mapped — the interposer is a no-op and the real DJI lookup runs. */
static atomic_int g_enabled = 0;

__attribute__((visibility("default")))
void fe_interposer_set_enabled(int on) {
    atomic_store_explicit(&g_enabled, on ? 1 : 0, memory_order_relaxed);
}

__attribute__((visibility("default")))
int fe_interposer_enabled(void) {
    return atomic_load_explicit(&g_enabled, memory_order_relaxed);
}

/* Placeholder for the real lookup. Signature is a guess based on the C-API
 * shape most embedded UI frameworks use: the glyph id (codepoint or index),
 * a font-face handle the caller already has, and output size. The real
 * function's name and argument order are TBD by font_probe. We keep the
 * fallthrough to a resolved `real` pointer so that once renamed, flipping
 * `interposer=false` at runtime restores stock rendering without a restart.
 *
 * Returns a pointer into the glyph bitmap (and its byte size via *out_size)
 * or NULL meaning "use the default/next lookup". */
typedef const void *(*lookup_fn)(void *face, unsigned glyph_id, size_t *out_size);

__attribute__((visibility("default")))
const void *fe_placeholder_glyph_lookup(void *face, unsigned glyph_id,
                                        size_t *out_size) {
    static lookup_fn real;
    if (!real) real = (lookup_fn)dlsym(RTLD_NEXT, "fe_placeholder_glyph_lookup");

    if (!fe_interposer_enabled()) {
        return real ? real(face, glyph_id, out_size) : NULL;
    }

    size_t atlas_size = 0;
    const void *atlas = fe_current_atlas(&atlas_size);
    if (!atlas || atlas_size == 0) {
        /* No user-chosen atlas is loaded — stock rendering. */
        return real ? real(face, glyph_id, out_size) : NULL;
    }

    /* Real activation (post-font_probe) will index into the atlas here using
     * the probed layout: `const void *g = (const uint8_t *)atlas + offsets
     * [glyph_id]; *out_size = sizes[glyph_id]; return g;`. Until then, fall
     * back so the UI keeps rendering through DJI's own path. */
    (void)glyph_id;
    (void)face;
    if (out_size) *out_size = 0;
    return real ? real(face, glyph_id, out_size) : NULL;
}
