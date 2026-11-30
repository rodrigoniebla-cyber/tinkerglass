#!/usr/bin/env python3
"""Build .dpf atlases: the goggles' MSP-DisplayPort OSD sheets, in another typeface.

The stock overlay draws from four bitmap font atlases: `MxDisplayPort{BF,INAV}{HD,Auto}Font`,
each a 16-column character grid whose cell index is `code = row*16 + col`. `osd_fonts.c` serves
these files in their place, so a sheet here must be exactly the size and code order of the
stock one:

    BFHD     576x540    16 x 10 cells of 36x54   DJI OSD symbol codes 0x00-0x9F
    BFAuto   704x660    16 x 10 cells of 44x66   same
    INAVHD   576x1728   16 x 32 cells of 36x54   INAV font codes 0x00-0x1FF
    INAVAuto 704x2112   16 x 32 cells of 44x66   same

Glyphs come from INAV's 24x36 character set (GPL-3.0, the art the osdfont mod bundles too):
the cell is exactly 1.5x a 24x36 cell (36x54) and 1.833x for Auto, so the source is upscaled and
centred; text sits on the stock baseline (y=42 of 54, y=51 of 66) so the OSD layout does not
move. The BF-coded sheet places the same art by meaning (DJI code -> INAV code, see below).

Pixel data is EW-compressed, the format the engine decodes: stock streams are LZW, and `lzw_encode`
writes the same thing; every stream is decoded again with `lzw_decode` before it is saved.

    gen_dpf.py --inav <inav-configurator>/resources/osd/digital/default/24x36 \
                  --out assets/inav.dpf --preview /tmp/bfhd.png
    gen_dpf.py --inav <...> --ttf ../../device/lib/ui/font/AtkinsonHyperlegible-Regular.ttf \
                  --out assets/atkinson.dpf
"""
import argparse
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

# atlas name -> (cell_w, cell_h, cols, rows)
SHEETS = {
    "MxDisplayPortBFHDFont": (36, 54, 16, 10),
    "MxDisplayPortBFAutoFont": (44, 66, 16, 10),
    "MxDisplayPortINAVHDFont": (36, 54, 16, 32),
    "MxDisplayPortINAVAutoFont": (44, 66, 16, 32),
}
BASELINE = {54: 42, 66: 51}           # measured on the stock sheets
TEXT = set(range(0x20, 0x60))         # ASCII slots (uppercase only, as in the stock sheets)
# In INAV's set these codes are symbols, not punctuation: draw those text slots from the TTF.
INAV_NOT_TEXT = {0x22, 0x24, 0x27}

# DJI OSD symbol code -> INAV 24x36 code, by meaning (INAV's io/dji_osd_symbols.h names).
DJI_TO_INAV = {
    0x01: 0x01, 0x04: 0x95, 0x05: 0x0A, 0x06: 0x1F, 0x07: 0x99, 0x08: 0x0B,
    0x0C: 0x82, 0x0D: 0x96, 0x0E: 0x97, 0x0F: 0x74, 0x10: 0xFE, 0x11: 0x10,
    0x12: 0x8B, 0x13: 0x17, 0x14: 0xAE, 0x15: 0xB0,
    0x18: 0xC8, 0x19: 0xC9, 0x1A: 0xCA, 0x1B: 0xCB, 0x1C: 0x1D, 0x1D: 0x1E,
    0x1E: 0x08, 0x1F: 0x09,
    0x57: 0x71, 0x71: 0x75, 0x75: 0x15, 0x76: 0x16,
    0x7A: 0xC2, 0x7B: 0x02, 0x7D: 0x83, 0x7E: 0x84, 0x7F: 0x76,
    0x89: 0x03, 0x98: 0x04, 0x99: 0x8D, 0x9A: 0x6A,
    0x9B: 0x9E, 0x9C: 0x9F, 0x9D: 0x91, 0x9E: 0x90, 0x9F: 0x8F,
}
for _i in range(7):                   # battery ladder, same order in both sets
    DJI_TO_INAV[0x90 + _i] = 0x63 + _i


# ---- EW LZW (inverse of EwDecompress) ---------------------------------------

def lzw_encode(data: bytes) -> bytes:
    """GIF-style LZW over 32-bit little-endian words, LSB first, 9..12-bit codes.

    Code widths follow the *decoder's* schedule (it adds its table entry one code later than the
    encoder), which is what EwDecompress expects; when the dictionary fills, a CLEAR is emitted.
    """
    out = []
    width, dec_free, prev = 9, 0x102, False
    table = {bytes([i]): i for i in range(256)}
    nxt = 0x102

    def emit(code):
        nonlocal width, dec_free, prev
        out.append((code, width))
        if prev and dec_free < 4096:
            dec_free += 1
            if dec_free == 1 << width and width < 12:
                width += 1
        prev = True

    def clear():
        nonlocal table, nxt, width, dec_free, prev
        emit(0x100)
        table = {bytes([i]): i for i in range(256)}
        nxt, width, dec_free, prev = 0x102, 9, 0x102, False

    clear()
    cur = b""
    for byte in data:
        nxt_seq = cur + bytes([byte])
        if nxt_seq in table:
            cur = nxt_seq
            continue
        emit(table[cur])
        if nxt < 4096:
            table[nxt_seq] = nxt
            nxt += 1
        else:
            clear()
        cur = bytes([byte])
    if cur:
        emit(table[cur])
    emit(0x101)

    bits = nbits = 0
    words = []
    for code, w in out:
        bits |= code << nbits
        nbits += w
        while nbits >= 32:
            words.append(bits & 0xFFFFFFFF)
            bits >>= 32
            nbits -= 32
    if nbits:
        words.append(bits & 0xFFFFFFFF)
    return struct.pack("<%dI" % len(words), *words)


def lzw_decode(stream: bytes, expect: int) -> bytes:
    words = struct.unpack("<%dI" % (len(stream) // 4), stream[: len(stream) // 4 * 4])
    nbits, pos = len(words) * 32, 0

    def code(n):
        nonlocal pos
        if pos + n > nbits:
            return None
        v = 0
        for i in range(n):
            v |= ((words[(pos + i) >> 5] >> ((pos + i) & 31)) & 1) << i
        pos += n
        return v

    out = bytearray()
    table = [bytes([i]) for i in range(256)] + [b"", b""]
    free, width, prev = 0x102, 9, None
    while len(out) < expect:
        c = code(width)
        if c is None or c == 0x101:
            break
        if c == 0x100:
            table, free, width, prev = table[:0x102], 0x102, 9, None
            continue
        if c < free:
            entry = table[c]
        elif c == free and prev is not None:
            entry = prev + prev[:1]
        else:
            raise ValueError("bad code %#x (free %#x)" % (c, free))
        out += entry
        if prev is not None and free < 4096:
            table.append(prev + entry[:1])
            free += 1
            if free == 1 << width and width < 12:
                width += 1
        prev = entry
    return bytes(out[:expect])


# ---- glyph sources ----------------------------------------------------------

class Inav:
    def __init__(self, directory: Path):
        self.dir = directory

    def glyph(self, code: int):
        p = self.dir / f"{code:03d}.png"
        return Image.open(p).convert("RGBA") if p.exists() else None


class Ttf:
    """ASCII from a TTF (sized so the widest character still fits the cell), symbols from INAV."""

    def __init__(self, path: Path, inav: Inav):
        self.path = path
        self.inav = inav
        self.px = 0
        self.font = None

    def prepare(self, target_cap: float, max_w: int):
        """Pick the size once per sheet: cap close to the stock one, widest glyph inside the cell."""
        px = max(6, round(target_cap / 0.72))
        f = ImageFont.truetype(str(self.path), px)
        widest = max(f.getlength(chr(c)) for c in TEXT if 0x21 <= c <= 0x7E)
        if widest > max_w:
            px = max(6, int(px * max_w / widest))
        self.px = px
        self.font = ImageFont.truetype(str(self.path), px)

    def glyph(self, code: int, cap: float):
        if code in TEXT and 0x21 <= code <= 0x7E:
            d = ImageDraw.Draw(Image.new("L", (1, 1)))
            b = d.textbbox((0, 0), chr(code), font=self.font, anchor="ls")
            if b[2] > b[0] and b[3] > b[1]:
                img = Image.new("L", (b[2] - b[0], b[3] - b[1]), 0)
                ImageDraw.Draw(img).text((-b[0], -b[1]), chr(code), font=self.font, fill=255,
                                          anchor="ls")
                return img.convert("RGBA")
        return self.inav.glyph(code)


# ---- sheet composition ------------------------------------------------------

def place(sheet, img, code, cw, ch):
    if img is None:
        return
    box = img.getchannel("A").point(lambda v: 255 if v > 25 else 0).getbbox()
    if not box:
        return
    img = img.crop(box)
    scale = cw / 24.0                       # 1.5x (HD), 1.833x (Auto)
    w, h = max(1, round(img.width * scale)), max(1, round(img.height * scale))
    if (w, h) != img.size:
        img = img.resize((w, h), Image.BICUBIC)
    r, c = divmod(code, 16)
    x0, y0 = c * cw, r * ch
    x = x0 + (cw - w) // 2
    y = y0 + BASELINE[ch] - h if code in TEXT else y0 + (ch - h) // 2
    sheet.alpha_composite(img, (x0 + max(0, x - x0), y0 + max(0, y - y0)))


def build(name, src, ttf, cap):
    cw, ch, cols, rows = SHEETS[name]
    sheet = Image.new("RGBA", (cw * cols, ch * rows), (255, 255, 255, 0))
    inav_coded = "INAV" in name
    for code in range(cols * rows):
        if inav_coded:
            img = ttf.glyph(code, cap) if ttf else src.glyph(code)
        elif code in TEXT:
            if ttf and code not in INAV_NOT_TEXT:
                img = ttf.glyph(code, cap)
            elif code in INAV_NOT_TEXT:
                img = ttf.glyph(code, cap) if ttf else None
            else:
                img = src.glyph(code) if 0x21 <= code <= 0x7E else None
        else:
            img = src.glyph(DJI_TO_INAV[code]) if code in DJI_TO_INAV else None
        place(sheet, img, code, cw, ch)
    return sheet


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--inav", type=Path, required=True,
                    help="INAV 24x36 art (inav-configurator resources/osd/digital/default/24x36)")
    ap.add_argument("--ttf", type=Path, help="draw the ASCII slots with this font instead")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--preview", type=Path, help="also write the BF HD sheet as PNG")
    a = ap.parse_args()

    src = Inav(a.inav)
    ttf = Ttf(a.ttf, src) if a.ttf else None

    head = bytearray(b"DPF1" + struct.pack("<HH", 1, len(SHEETS)))
    body = bytearray()
    off = len(head) + 64 * len(SHEETS)
    for name, (cw, ch, cols, rows) in SHEETS.items():
        cap = 30 * ch / 54                       # stock cap: 30 px at 54, 36 px at 66
        if ttf:
            ttf.prepare(cap, cw - 6)
        sheet = build(name, src, ttf, cap)
        px = bytearray()
        data = sheet.tobytes()                   # RGBA
        # Stock streams are straight alpha (e.g. 239,239,239,221): the engine premultiplies when
        # it decompresses. So inks go in as white with coverage as alpha.
        for i in range(3, len(data), 4):
            px += bytes((255, 255, 255, data[i]))
        stream = lzw_encode(bytes(px))
        if lzw_decode(stream, len(px)) != bytes(px):
            raise SystemExit(f"{name}: LZW round-trip mismatch")
        w, h = sheet.size
        head += name.encode().ljust(32, b"\0")
        head += struct.pack("<HHHHHHI", cw, ch, w, h, cols, rows, off)
        head += b"\0" * (64 - 48)                # header stride is 64 (see osd_fonts.c)
        body += stream
        off += len(stream)
        if a.preview and name == "MxDisplayPortBFHDFont":
            sheet.save(a.preview)
        print(f"    {name:26s} {w}x{h}  {len(stream)} B")

    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_bytes(bytes(head) + bytes(body))
    print(f"  {a.out}  {len(head) + len(body)} bytes")


if __name__ == "__main__":
    main()
