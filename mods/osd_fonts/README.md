# osd_fonts

Choose the typeface of the **flight controller's OSD** — the overlay a Betaflight or INAV flight
shows (`410 MA/h/KM`, `fly mn`, `ALT 32 M`, `LQ`, `km/h`, the battery and the signal bars).

That overlay is not text the goggles rasterise: it is a character grid drawn from four bitmap font
atlases, `MxDisplayPort{BF,INAV}{HD,Auto}Font`. Each is a 16-column sheet of cells whose index is
`code = row*16 + col`; which one is used depends on the goggles' *Canvas layout* (30×16 default,
53×20 HD) and *FC type* (BF / INAV) settings. This mod serves its own sheets in their place:

- **fonts** — the UI asks for the active atlas with `EwLoadResource(descriptor, vmt)`, so the mod
  interposes that one function and hands the engine an object built from our sheet. Everything
  else passes through, so `font=dji` (and every resource that is not an atlas) is untouched.
- **nothing else** — the goggles' own UI, its OSD icons and the four `DuFontOSD*` text faces are
  not involved. For those, see the `osdfont` mod (same series), which changes only the typeface.

| `font=` | Source | Licence |
|---|---|---|
| `dji` (default) | nothing served — byte-identical to stock | — |
| `inav` | INAV's 24×36 character set | GPL-3.0 (bundled with its licence text) |
| `betaflight` | Betaflight's MAX7456 set on the BF canvas, INAV's on the INAV canvas | GPL-3.0 |
| `atkinson` | Atkinson Hyperlegible text, INAV's symbols | SIL OFL 1.1 / GPL-3.0 |
| `uploaded` | `data/osd_fonts/osd_fonts.dpf`, written by the app | user's |

`inav` and `betaflight` differ in the **BF canvas**: Betaflight's overlay is drawn from the
symbols of Betaflight's own character set, so `betaflight` takes that art 1:1 (156 of the 157
cells DJI draws) while `inav` has to map its art by meaning and leaves what INAV has no
counterpart for empty — the nine artificial-horizon bars, the progress-bar pieces and the sixteen
direction arrows. The INAV canvas is the same in both, because that is the canvas an INAV flight
controller draws on.

Betaflight's art is 12×18, so it can only be scaled by an integer factor and its cap comes out at
24 px against DJI's 28 (HD) — crisp and pixel-exact, a little smaller. INAV's 24×36 art is
antialiased, so it is scaled to DJI's cap (26 px HD / 32 px Auto) and looks the same size as stock.

### How a sheet maps onto the stock one

`gen_dpf.py` writes a `.dpf` with all four sheets at exactly the stock sizes, so nothing else
has to change: the renderer still scrolls one cell at a time, and every element keeps its place.

| Sheet | Size | Grid | Code space |
|---|---|---|---|
| `BFHD` | 576×540 | 16 × 10 of 36×54 | DJI OSD symbol codes 0x00–0x9F |
| `BFAuto` | 704×660 | 16 × 10 of 44×66 | same |
| `INAVHD` | 576×1728 | 16 × 32 of 36×54 | INAV font codes 0x00–0x1FF |
| `INAVAuto` | 704×2112 | 16 × 32 of 44×66 | same |

Text sits on the stock baseline (y=42 of 54, 51 of 66) and is centred in its cell, so an element
that is right-aligned stays right-aligned. The pixel streams are EW's own LZW, straight alpha,
white ink — exactly the encoding the stock atlases use (for the two satellite frames the encoder
reproduces DJI's stream byte for byte).

Known gaps in `inav`: symbols DJI draws that INAV's set has no counterpart for — the nine
artificial-horizon bars, the progress-bar pieces, the 16 direction arrows and the BF-specific
half-screen AH plates — are left empty (in `betaflight` the BF canvas has them, and 0x22/0x24/0x27
stay empty there because INAV's set holds a symbol instead of `" $ '`). DJI's own art is also
opaque-white with a ~25 % black edge; ours is plain antialiased white, so text is slightly softer
over bright video.

### Building an atlas

The art comes from the two configurators (both GPL-3.0), fetched once:

```sh
git clone --depth 1 --filter=blob:none --sparse https://github.com/iNavFlight/inav-configurator
git -C inav-configurator sparse-checkout set resources/osd
curl -LO https://raw.githubusercontent.com/betaflight/betaflight-configurator/master/resources/osd/1/betaflight.mcm
```

Each set fills the canvas whose code space it is native to; `--bf` without `--inav` fills both
with Betaflight's codes instead (the INAV canvas then only has what the code map covers).

```sh
INAV=inav-configurator/resources/osd/digital/default/24x36

python3 mods/osd_fonts/gen_dpf.py --inav $INAV \
    --out mods/osd_fonts/assets/inav.dpf

python3 mods/osd_fonts/gen_dpf.py --inav $INAV --bf betaflight.mcm \
    --out mods/osd_fonts/assets/betaflight.dpf

python3 mods/osd_fonts/gen_dpf.py --inav $INAV \
    --ttf ../../device/lib/ui/font/AtkinsonHyperlegible-Regular.ttf \
    --out mods/osd_fonts/assets/atkinson.dpf

python3 mods/osd_fonts/test_dpf.py assets/betaflight.dpf   # parses like the mod, decodes every sheet
```

`gen_dpf.py --preview out.png` also writes the BF HD sheet as PNG, which is the quickest way
to see what a pack will look like.

```sh
./tg dev build --only=osd_fonts --experimental
./tg dev push osd_fonts --experimental     # reload the UI (no reboot)
```

Verified on the goggles with an aircraft sending OSD: the overlay draws in the pack's typeface and
DJI's own UI stays as it is. Without an aircraft the goggles never ask for an atlas — the mod then
logs `ready: …` and nothing else — and note that when they do ask, they load **both** canvases
(BFAuto and BFHD) even with a single canvas selected, so a pack has to carry all four sheets.

The bundled art is redistributed under GPL-3.0 (`LICENSE-GPL3.txt`): INAV's character set from
inav-configurator and Betaflight's from betaflight-configurator, both `resources/osd`.

SPDX-License-Identifier: AGPL-3.0-or-later
