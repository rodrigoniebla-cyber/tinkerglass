# font_engine — what v0.1 is and what v0.2 needs

**Status:** v0.1.1 wires the data-side loader. It builds, loads,
mmaps the selected atlas from `data/font_engine/<name>.atlas`
(falls back to stock if the file is missing / too big / can't be
mapped) and exposes the region through `fe_current_atlas()`. It
still does **not** replace any glyphs — the interposer is what the
next hardware round (`font_probe` output) unblocks.

## What we found on the Goggles 3

- **No standard fonts.** `/system/fonts` is empty; no `.ttf`, `.otf`,
  `.pcf`, `.bdf` anywhere on `/system` or `/vendor`.
- **No freetype / HarfBuzz / Qt / LVGL.** DJI's UI stack does not use the
  usual font-rendering libraries.
- `/system/etc/extern_bitmap/` holds **background JPEGs**, not glyphs
  (`background_disconnect.jpg`, `img_guide_with_osd_dark.jpg`,
  `screenprotector_*.jpg`).
- The main UI binary is `/system/bin/dji_glasses` (338 KB loader). Real
  rendering happens in dynamically loaded libraries not yet mapped.

Conclusion: the OSD text is drawn from a **baked-in bitmap glyph atlas**
inside one of the goggles' private libraries (or possibly in a kernel
overlay), not from a replaceable font file. Shipping a new "font" means
shipping a new atlas and getting the renderer to look at ours.

## What v0.2 needs

1. **Find the atlas.** Run the `font_probe` binary in `bin/` against a
   live `dji_glasses` (see `docs/next-session.md`). It sorts the r--p
   regions by size; the atlas is one of them. Narrow further by
   `readelf -a` on the biggest non-libc library in that list, looking
   for glyph-sized `.rodata` symbols.
2. **Pick an interposition point.** Candidates in order of safety:
   - `LD_PRELOAD` the character-to-bitmap lookup. We need to identify the
     function (likely `_ZN…glyph…lookup…` or similar) by scanning
     `dji_glasses`' GOT/PLT for calls into the glyph atlas's library.
   - Patch the atlas in memory after it's loaded — requires knowing its
     exact layout.
   - Intercept the pixel blit (further downstream, less risky but slower).
3. **Define the bundle format.** The mod's `data` slot already accepts a
   `fonts.zip`; the atlas-converter can live on the host side under
   `host/cli/src/fonts.ts`.
4. **Fallback to stock.** If the chosen atlas doesn't cover a glyph the UI
   asks for, fall back to the original. Never return a missing glyph.

## AGENTS.md map

- **Rule 1** (no `/system` writes): the alternative atlases live under
  `/data/vendor/tinkerglass/data/font_engine/`, read-only from the mod.
- **Rule 2** (no DJI self-test scripts): nothing in the recon ran `test_*`.
- **Rule 4** (nothing from a firmware dump): the atlas-finder must not
  copy DJI's atlas into this repo. We can document offsets at runtime; we
  cannot ship them.

## Open questions before v0.2 is worth starting

- Which library owns the atlas? (Needs a `/proc/*/maps` dump during UI.)
- Is the atlas 1-bit, 4-bit alpha, or full RGBA?
- Is there a per-locale table we'd need to rewrite in parallel?
