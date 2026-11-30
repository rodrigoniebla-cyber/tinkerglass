#!/usr/bin/env python3
"""Read a .dpf the way osd_fonts.c does and check every sheet decodes to its stated size."""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_dpf import SHEETS, lzw_decode

EXPECT = {name: (cw * 16, ch * rows) for name, (cw, ch, cols, rows) in SHEETS.items()}


def check(path):
    d = Path(path).read_bytes()
    assert d[:4] == b"DPF1" and struct.unpack_from("<H", d, 4)[0] == 1, "magic/version"
    count = struct.unpack_from("<H", d, 6)[0]
    assert 8 + 64 * count <= len(d), "header fits"
    seen = set()
    for i in range(count):
        h = 8 + 64 * i
        name = d[h:h + 32].rstrip(b"\0").decode()
        cw, ch, fw, fh, cols, rows, off = struct.unpack_from("<HHHHHHI", d, h + 32)
        assert name in SHEETS, f"unexpected sheet {name}"
        assert (cw, ch, cols, rows) == SHEETS[name][0:1] + SHEETS[name][1:2] + SHEETS[name][2:], name
        assert (fw, fh) == EXPECT[name], f"{name}: {fw}x{fh} != {EXPECT[name]}"
        assert off < len(d), f"{name}: offset past end"
        nxt = struct.unpack_from("<I", d, 8 + 64 * (i + 1) + 44)[0] if i + 1 < count else len(d)
        stream = d[off:nxt]
        px = lzw_decode(stream, fw * fh * 4)
        assert len(px) == fw * fh * 4, f"{name}: decoded {len(px)} bytes"
        alphas = {px[j] for j in range(0, len(px), 4)}
        assert all(px[j] == 255 for j in range(0, len(px), 4)), f"{name}: ink is not white"
        seen.add(name)
        used = sum(1 for j in range(0, len(px), 4) if px[j + 3])
        print(f"  {name:26s} {fw}x{fh}  {cols}x{rows} cells of {cw}x{ch}  "
              f"{len(stream):7d} B stream, {used:6d} ink px, {len(alphas)} alpha levels")
    missing = set(SHEETS) - seen
    assert not missing, f"missing sheets: {missing}"
    print(f"  OK: {path} ({len(d)} bytes, {count} sheets)")


if __name__ == "__main__":
    for p in sys.argv[1:] or ["assets/inav.dpf", "assets/atkinson.dpf"]:
        check(Path(__file__).resolve().parent / p if not Path(p).is_absolute() else p)
