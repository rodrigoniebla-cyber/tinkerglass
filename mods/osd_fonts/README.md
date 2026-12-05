# osd_fonts

Choose the typeface of the **flight controller's OSD** — the overlay a Betaflight or INAV flight
shows (`410 MA/h/KM`, `fly mn`, `ALT 32 M`, `LQ`, `km/h`, the battery and the signal bars).

That overlay is not text the goggles rasterise: it is a character grid drawn from four bitmap font
atlases, `MxDisplayPort{BF,INAV}{HD,Auto}Font`. Each is a 16-column sheet of cells whose index is
`code = row*16 + col`; which one is used depends on the goggles' *Canvas layout* (30×16 default,
53×20 HD) and *FC type* (BF / INAV) settings. This mod serves its own sheets in their place.

**The typeface and the symbols are two settings.** A sheet holds the ASCII cells (0x20–0x5F) and
the symbol cells (units, batteries, arrows, artificial horizon); the mod takes the first from the
text layer and everything else from the icons layer, and composes them when the goggles ask for an
atlas. That is why the two choices do not multiply into files.

| `font=` | Text from | Licence |
|---|---|---|
| `auto` (default) | the canvas's own set: Betaflight's art on the BF canvas, INAV's on the INAV canvas | GPL-3.0 |
| `inav` | INAV's digital OSD set, 36×54 native (1:1 on HD, 1.222× on Auto) | GPL-3.0 |
| `betaflight`, `clarity`, `default`, `bold`, `digital`, `large`, `vision` | Betaflight's MAX7456 fonts, 12×18 at an integer 3× | GPL-3.0 |
| `atkinson` | Atkinson Hyperlegible, rasterised at DJI's cap | SIL OFL 1.1 |
| `uploaded` | your own font, converted in the app | user's |
| `dji` | DJI's own typeface, read from the running UI (nothing of it is stored) | — |

| `icons=` | Symbols from |
|---|---|
| `auto` (default) | the canvas's own set |
| `betaflight` / `inav` | that set's symbols, on both canvases (mapped by meaning) |
| `dji` | DJI's own art, read from the running UI — nothing of it is redistributed |
| `dji` + `font=dji` | nothing served: the OSD stays exactly stock |

`font=auto icons=auto` is what a flight wants and the default. Betaflight's 12×18 art is one bit
per pixel, so it can only be scaled by an integer factor: its cap comes out at 24 px against
DJI's 28 (HD), crisp and a little smaller. INAV's art is antialiased and shipped at exactly the HD
cell size, so it is placed 1:1 — the first packs upscaled the 24×36 art and looked soft.

The goggles' own UI, its icons and its four `DuFontOSD*` text faces are not touched; for those see
the `osdfont` mod (same series).

On the goggles, with an aircraft sending a Betaflight OSD (`tg dev snap`, the air unit idle so
the video is black):

| | |
|---|---|
| ![DJI's own atlas](screenshots/stock.png) | ![font=auto icons=auto](screenshots/auto.png) |
| DJI's (`font=dji icons=dji`) | `auto` (default): Betaflight's own art on the BF canvas |
| ![font=inav](screenshots/inav.png) | ![font=atkinson icons=inav](screenshots/atkinson-inav-symbols.png) |
| `font=inav`: INAV's text, Betaflight's symbols | `font=atkinson icons=inav` |

### Changing it

Both settings are **live**: a new choice costs no UI restart and shows on the next frame. The mod
asks the DisplayPort view to re-read its atlas and hands it a new one, so the engine decodes it
afresh instead of reusing the surfaces it made from the old. Only while there is no view — no
flight controller has sent an OSD since the UI started, or its OSD session has ended — does the
change land with the next OSD session instead.

In the app, the mod's card has the two dropdowns and a converter: pick any `.ttf`/`.otf`, it is
rasterised into a text layer here (the goggles cannot rasterise a font) and uploaded as
`uploaded`.

### Building an atlas

The art comes from the two configurators (both GPL-3.0). Fetch them once, at the commits the
files in `assets/` are built from:

```sh
for r in iNavFlight/inav-configurator:95504dcea167685e2f9adb08f5f17d6ff1a7462f \
         betaflight/betaflight-configurator:6217355e08dec272de5c2fae43bae7427ca78377; do
  dir=$(basename ${r%:*})
  git clone --filter=blob:none --sparse https://github.com/${r%:*}
  git -C $dir sparse-checkout set resources/osd
  git -C $dir checkout ${r#*:}
done
```

```sh
INAV=inav-configurator/resources/osd/digital/default
BF=betaflight-configurator/resources/osd/1

python3 mods/osd_fonts/gen_dpf.py --inav $INAV --layer text  --out mods/osd_fonts/assets/text-inav.dpf
python3 mods/osd_fonts/gen_dpf.py --inav $INAV --layer icons --out mods/osd_fonts/assets/icons-inav.dpf
python3 mods/osd_fonts/gen_dpf.py --bf $BF/betaflight.mcm --layer icons --out mods/osd_fonts/assets/icons-betaflight.dpf
for f in betaflight clarity default bold digital large vision; do
  python3 mods/osd_fonts/gen_dpf.py --bf $BF/$f.mcm --layer text --out mods/osd_fonts/assets/text-$f.dpf
done
python3 mods/osd_fonts/gen_dpf.py --inav $INAV --layer text \
    --ttf device/lib/ui/font/AtkinsonHyperlegible-Regular.ttf \
    --out mods/osd_fonts/assets/text-atkinson.dpf

python3 mods/osd_fonts/test_dpf.py mods/osd_fonts/assets/*.dpf    # parses like the mod, decodes every sheet
```

`--layer text` writes a **sparse** layer: only the four rows that hold codes 0x20–0x5F, and only
the two BF sheets (the ASCII cells are the same on both canvases, the loader falls back by cell
size). That is 10–30× less pixel data than a full sheet — the whole asset set is ~520 KB.
`--layer icons` writes the symbol cells of all four sheets. Without `--layer` you get a complete
pack (what the app's converter does not produce; it makes a text layer).

`gen_dpf.py --preview out.png` also writes the BF HD sheet as PNG, which is the quickest way
to see what a pack will look like.

```sh
./tg dev build --only=osd_fonts
./tg dev push osd_fonts                    # reload the UI (no reboot)
```

Verified on the goggles with an aircraft sending a Betaflight OSD: the text and symbol layers
compose into full atlases (576×540 HD, 704×660 Auto), every setting switches live, back to DJI's
included, and DJI's own UI stays as it is. The INAV canvas has not been tried on hardware yet.
Without an aircraft the goggles never ask for an atlas — the mod then logs `ready: …` and nothing
else — and when they do ask, they load **both** canvases (BFAuto and BFHD) even with a single
canvas selected.

The composition is also host-tested (`test/pack.test.ts` runs `dpf.h`, the code the mod uses,
against every bundled layer and against damaged files); a text layer whose cells do not match the
atlas, or any pack that does not parse, leaves DJI's atlas in place.

Sources, commits and licences of the bundled art: [FONTS.md](FONTS.md). The bundle installs
that file and the licence texts next to the assets.

SPDX-License-Identifier: AGPL-3.0-or-later
