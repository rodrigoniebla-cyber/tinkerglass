# analog — receive 5.8 GHz analog FPV on the Goggles 3

This branch carries one mod: `analog`. It adds an **Analog FPV** screen to the
goggles' menu that tunes, scans and receives analog 5.8 GHz FPV video on the
goggles' Sparrow2 radio die, and puts the decoded picture on the panel.

Built on **OpenDJI** ([LAP87/OpenDJI](https://github.com/LAP87/OpenDJI), MIT).
Everything here is receive-only and RAM-only; a power-cycle restores stock.

## What it does

The Sparrow2 die (the "pigeon") has a 4-chain 5.8 GHz SDR that stock firmware
only uses for DJI's own digital link. OpenDJI found how to load a volatile hook
into its Cortex-M7 AP that exposes raw I/Q over a spare USB interface. This mod
is the tinkerglass front end for that:

| | |
|---|---|
| **Analog FPV** (menu) | opens the control screen: band, channel, Tune, Scan all bands, Start/Stop receive, live signal + sync |
| `analog_bridge` (bin) | that control screen (`tg_ui` app); shells to the tools below |
| `analog.so` (preload) | in `dji_glasses`: finds the UI's 1920×1080 pixel surfaces and blits the daemon's decoded 640×360 canvas 2× onto them |

### Control screen

- **Band** — R, A, B, E, F, H, L (left/right)
- **Channel** — 1–8 (left/right)
- **Tune** — start the daemon if needed, tune to the selected channel
- **Scan all bands** — 68-channel sweep; jumps to the strongest
- **Start/Stop receiving** — Stop also runs `CMD_RESTORE_DIGITAL` (stock O4
  scanning back in <100 ms)
- **Status** — pigeon slot, hook PING, signal dBm, FM-CVBS sync %

## Prerequisites

1. **Pigeon on a `za530_*` slot.** The hook is built for DJI fw-1400, which is
   exactly what `za530_lite` / `za530_pro` ship. Switch it in the **stock UI**
   (this mod does not): `./tg stop`, then **Linking → O4** (= `za530_lite`),
   reboot. Revert with **Linking → Avata 2** (= `wa520`). The choice persists
   across reboots.
2. **Tinkerglass running** on the goggles (`./tg start`), with a host `adb`
   (`./tg adb`).
3. Python 3 on the PC (for the bringup only).

## Setup (once)

From this directory, on the PC:

```sh
adb devices                          # the goggles must be listed
mods/analog/tools/stage.sh stage     # push the OpenDJI tools to /data/local/tmp
mods/analog/tools/stage.sh bringup   # load the hook (once per power-cycle)
```

`bringup` runs OpenDJI's `s2_ap_bringup.py`: it boots the Sparrow2 into LK,
patches one word in the AP's init table, loads the hook into ITCM, and brings
the die back up. 100% volatile. It needs the `za530_*` slot above.

Then install/start the mod as usual:

```sh
./tg dev push analog            # RAM install of this working tree
```

## Use

More → **Analog FPV** → pick a band and channel → **Tune**. The picture shows
when the FM-CVBS demod locks (sync % rises). Back closes the screen; the
picture stays on the panel while the daemon runs. **Stop receiving** restores
digital.

Command line, if you prefer (`./tg dev shell`):

```sh
/data/local/tmp/s2_sdr_daemon --scan-once all     # sweep, write scan-results.txt
/data/local/tmp/s2_sdr_daemon --analog 5806 --frames 10
/data/local/tmp/s2_usb3_ctl ping                  # hook liveness
/data/local/tmp/s2_usb3_ctl restore               # stock digital scanning
```

## Architecture

```
menu → analog_bridge (this mod)                    ← control screen (tg_ui)
        │  writes odji/analog.cmd, runs tools
        ├── s2_sdr_daemon --daemon                 ← scan / tune / FM-CVBS demod
        │     ├── odji/analog.cmd                  ← set-mode analog band R ch 5 freq 5806
        │     ├── odji/analog.status               ← link, signal_db, frames
        │     └── odji/sdr-canvas.bin              ← 640×360 ARGB decoded picture
        └── s2_usb3_ctl ping|restore
              │ (usbfs iface 10, EP 0x0b OUT / 0x8b IN, USB3)
              ▼
        Sparrow2 die: volatile AP hook ↔ RXDFE → dump engine → SHARERAM → USB3
```

`analog.so` (LD_PRELOAD into `dji_glasses`) runs a worker thread: it finds the
1920×1080 pixel surfaces the UI renders (exactly `1920*1080*4` rw
dmabuf/ion/gralloc mappings in `/proc/self/maps`) and blits the canvas 2×
centred into them when the canvas mode is analog or scan. Anything that is not
an exact-size writable surface is never touched, and
`/data/local/tmp/odji/sdr-view-off` is a kill switch.

## Safety

- **Receive-only.** The hook hard-blocks writes to TXDFE
  (`0x52080000..0x5209ffff`) and the CP/TX-release registers
  (`0x50013150..0x5001315f`), returning `0xe0000001`.
- **No permanent change.** The hook lives in the AP's ITCM in RAM; the slot
  switch is a pointer re-point done by DJI's own agent from its stock UI.
  `bootarea.img` stays stock; nothing is flashed; `/system` is untouched
  (dm-verity).
- **Fully revertible:** Linking → Avata 2, reboot; or just power-cycle.
- The mod never touches `/dev/mem`, the hook protocol bytes, or die registers —
  it shells to the vetted binaries.

## Files

```
mod.json                     menu entry, build units, metadata
bridge/analog_bridge.c       the control screen (AGPL)
bridge/analog_view.c         display interposer → analog.so (AGPL)
assets/icon.rgba             menu icon
third_party/opendji/         MIT LICENSE + attribution
tools/stage.sh               push the tools / load the hook from a PC
tools/opendji/               prebuilt OpenDJI tools (MIT) + src/ for audit
test/analog.test.ts          manifest, canvas format, and the screen on the host
```

## License / attribution

OpenDJI's tools and sources are **MIT** (© 2026 LAP87); their notice is in
`third_party/opendji/LICENSE` and `third_party/opendji/NOTICE.md`. This mod's
own C code is **AGPL-3.0-or-later**.

## Known limits

- The hook load (`s2_ap_bringup.py`) is a PC-side step once per power-cycle,
  not something the menu does.
- The on-screen video path is built and host-tested but not yet confirmed on
  hardware.
- 2-of-4 antennas by default; all four need
  `s2_usb3_ctl iq <out> <len> 0x00103100 0x0f 0xffff`.
