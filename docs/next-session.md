# Next session: run the three recon probes on a Goggles 3

The scaffolds are in place; what's missing is three outputs from a plugged-in
Goggles 3. Each one unblocks v0.2 of its mod.

## Prerequisites

1. A Goggles 3 on fw 01.00.1600 plugged in over USB, DUML/ADB enabled
   (`./tg adb`).
2. A build with the experimental mods included:
   ```sh
   ./tg dev build --experimental
   ```
3. A RAM install of the bundle:
   ```sh
   ./tg dev push --experimental camera_pip font_engine mobile_bitrate
   ```

**For camera_probe and font_probe, boot stock DJI first** — tinkerglass
stops `dji_camera3` and `dji_glasses`, and the subdev / maps data we want
only exists while those are running.

```sh
./tg boot never   # kill-switch tinkerglass at the next boot
# power-cycle the goggles
./tg dev push --experimental camera_pip font_engine mobile_bitrate
```

Then run each probe over the ADB shell.

## camera_probe → which snsr_intf is Real View

```sh
./tg dev shell '/vendor/tinkerglass/current/mods/camera_pip/bin/camera_probe'
```

**Expected shape** (same as `tg dev probe` camera section, plus live formats):
each `/dev/v4l-subdev*` with its `VIDIOC_SUBDEV_G_FMT` result. The Real View
sensor is the `snsr_intf*` whose active format matches the outward camera's
native resolution (not 0×0).

**What it unblocks:** `camera_pip` can open `/dev/v4l-subdev<N>` directly
in v0.2 instead of probing at startup. The compositing strategy for
PiP onto the GUI plane is pre-designed in
[docs/compose-overlay.md](compose-overlay.md) — once the probe lands,
pick Option 1 (plane injection) or fall back to Option 2 (GUI-buffer
blit) based on which display planes stay idle during a stock boot
trace.

**If every subdev reports 0×0:** `dji_camera3` isn't running. You're in
tinkerglass boot — run `./tg boot never` and power-cycle.

## font_probe → which library carries the glyph atlas

```sh
./tg dev shell '/vendor/tinkerglass/current/mods/font_engine/bin/font_probe'
```

**Expected shape:** `dji_glasses` pid and its r--p regions sorted by size,
largest first. The atlas is one of them — likely a private DJI library
(not libc / libm / linker). Compare the first few sizes against known
glyph-atlas magnitudes (hundreds of KB to a few MB, aligned to a page).

**What it unblocks:** `font_engine` can `LD_PRELOAD`-interpose the
atlas-lookup function once we know which library's `.rodata` holds the
atlas (and its offset). The override shape already ships in
`mods/font_engine/interposer/interposer.c` as a scaffold
(`fe_placeholder_glyph_lookup`) — once the probe names the real
function, rename the symbol there and flip the `interposer` config
to `true`. Follow-up: `readelf -a /vendor/lib/.../<lib>.so` on the
host side to narrow down the symbol.

**If dji_glasses isn't running:** same fix as above — stock boot.

## duml_probe → which daemon owns the live-view bitrate opcode

Run this **twice** — once before and once after moving the stock
live-view bitrate slider — and diff:

```sh
./tg dev shell '/vendor/tinkerglass/current/mods/mobile_bitrate/bin/duml_probe' > /tmp/duml-before.txt
# Open the DJI menu, change the live-view bitrate, confirm
./tg dev shell '/vendor/tinkerglass/current/mods/mobile_bitrate/bin/duml_probe' > /tmp/duml-after.txt
diff /tmp/duml-before.txt /tmp/duml-after.txt
```

The endpoint whose holder's open-fd state changed between runs is the
one that carried the opcode. Then sniff that endpoint.

Android's `toybox` doesn't ship `strace`; check what the goggles have
first:

```sh
./tg dev shell 'which strace ltrace; ls /system/xbin /vendor/bin 2>/dev/null | grep -iE "strace|ltrace"'
```

If nothing shows up, push an aarch64 strace build to the mod's data slot
(static-linked musl, ~500KB; a prebuilt lives in
[strace/termux-packages](https://github.com/termux/termux-packages/releases)
or build one from source). Then:

```sh
./tg dev shell --permissive "/data/vendor/tinkerglass/data/mobile_bitrate/strace -p <pid> -e read,write -s 128 -o /data/vendor/tinkerglass/data/mobile_bitrate/duml-trace.txt"
# move the slider again
./tg dev shell 'cat /data/vendor/tinkerglass/data/mobile_bitrate/duml-trace.txt'
```

Alternative if strace isn't available: use the DUML frame hooks DJI
already exposes. `/sys/class/tty/ttyS*/counters` and `/proc/tty/driver/*`
show byte counts per serial port — diff those across a slider move and
the counter that jumped carries the opcode.

The DUML frame around the slider move contains the opcode. Decode with
the existing DUML parser in `host/core/src/duml.ts` (there's a test at
`host/core/test/duml.test.ts` that shows the frame layout).

**What it unblocks:** `mobile_bitrate` can send the same opcode in v0.2
and the slider in the menu does what the stock one does.

**Safety:** duml_probe is read-only — it reads `/proc/<pid>/fd` and
doesn't open any device. `strace -p <pid>` needs permissive SELinux
(`--permissive` gives a short window). Don't leave strace running; it
slows the daemon. The /sys counters alternative is pure read of
kernel counters — safer than strace.

## After all three runs

Paste the three outputs into a next-session message. That's enough to
land v0.2 of `camera_pip`, `font_engine` and `mobile_bitrate` without
another hardware round-trip.

## Related

- `docs/safety.md` — what has and hasn't been validated on hardware
- `mods/<id>/RESEARCH.md` — per-mod v0.2 notes
- `host/cli/src/probe.ts` — `./tg dev probe` (the complement: host-side
  scan over `/sys/class/video4linux/*`, `/proc/modules`, `/proc/<pid>/maps`)
