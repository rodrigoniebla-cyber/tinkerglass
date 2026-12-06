# camera_pip — what v0.1 is and what v0.2 needs

**Status:** v0.1 is a scaffold. It builds, loads, registers a menu entry and
reads its config. It does **not** yet capture camera frames or composite
them. v0.2 needs the following.

## What we found on the Goggles 3

- `/dev/media0` plus `/dev/v4l-subdev{3..23}` and `/dev/video{1..20}` —
  the camera + ISP exposed through the standard Linux media framework.
- Named subdevs (from `/sys/class/video4linux/*/name`; full list via
  `./tg dev probe`):
  - `snsr_intf0`, `snsr_intf1`, `snsr_intf2` — **three** sensor
    interfaces. Goggles 3 has multiple cameras; the outward-facing
    Real View is one of these. Still need to probe each with
    `VIDIOC_SUBDEV_G_FMT` to tell them apart.
  - `yuv_snsr`, `gracex` — sensor front-ends.
  - `raw_bin`, `raw_dns`, `raw_writer`, `raw_pix`, `raw_len` — raw ISP
    stages (binning, denoise, writer).
  - `b2r`, `r2y`, `ycc`, `yuv_rd` — color-space conversion.
  - `data_mux0..2` — stream multiplexers (one per sensor).
  - `pattern_gen0..2` — pattern generators (test cards).
  - `mipi_tx`, `vtx` — MIPI/video transmitter to the display.
  - `hum_enc` — user-mode encoder bridge.
  - `vis` — visual/display subdev.
- Video nodes (20 total; the threes mirror the three sensors):
  - `video1 (vdev<rin>)` — raw in.
  - `video2 (vdev<yin>)` — Y-plane in.
  - `video3..5 (vdev<bout0..2>)` — bayer-out per sensor.
  - `video6..8 (vdev<sideband0..2>)` — sideband per sensor.
  - `video9..11 (vdev<cout0..2>)` — "c" out per sensor.
  - `video12..14 (vdev<yout0..2>)` — YUV out per sensor (likely the
    capture node camera_pip wants for Real View).
  - `video15..16 (vdev<vout0..1>)`, `video17..19 (vdev<hout0..2>)`,
    `video20 (vdev<dout>)` — display-path outputs.
- DJI's own binaries: `dji_camera3`, `start_cam.sh`, `cam_dt_cmdline`.
  These own the camera on stock boot. We **must not** fight them — tinkerglass
  runs alongside DJI's UI, not instead of it.

## What v0.2 needs to work

1. **Identify the Real View sensor.** Narrow the three `snsr_intf*` by
   opening each with `VIDIOC_SUBDEV_G_FMT`. The air-unit feed on the
   Goggles 3 comes in on the "yin" video pipe (video2); the outward
   camera is one of `snsr_intf0..2` landing on `yout0..2`.

   A `camera_probe` binary ships in `mods/camera_pip/bin/camera_probe`
   that does this. Run it in stock DJI boot (not tinkerglass boot) so
   `dji_camera3` has configured the pipeline; in tinkerglass boot every
   subdev reports 0x0 because the UI that owns the pipeline is stopped.
   Tested in tinkerglass mode: the probe runs and is safe (read-only
   ioctl, no VIDIOC_SUBDEV_S_FMT), it just gets zeros. The simplest way
   to get it running against a live pipeline is to boot stock DJI
   (`./tg boot never` then power-cycle), run the probe over ADB, and
   match the output resolution to the known Real View sensor spec.
2. **Share the frames, don't grab the device.** `dji_camera3` already holds
   the capture. Options:
   - A kernel `/dev/v4l2loopback`-style tap, if present (none found so far).
   - Interpose `VIDIOC_DQBUF` in `dji_camera3` through `LD_PRELOAD` and fan
     the buffer out to a shared-memory ring our compositor reads. Same
     approach as `core.display`'s SHM screencap worker.
   - Ask DJI's own Real View pipeline (via DUML) to render into a second
     surface that we can read.
3. **Composite the PiP.** `core.display` already owns the GUI plane. Add a
   new entry point to it (`core.display::compose_overlay(plane_id, rect,
   buffer)`) and have `camera_pip` push one frame per vsync into it. The
   corner + `size_pct` config maps to the rect.
4. **Vsync pacing + no tearing.** The main picture runs at 90/100 Hz on
   stock. The camera is likely 30 fps. Repeat-frame the PiP; don't stall
   the main plane.

## AGENTS.md map

- **Rule 1** (no `/system` writes): capture only, writes stay in `/data`.
- **Rule 2** (no DJI self-test scripts): **do not run** `cam_test_vst.sh`,
  `dji_zv902_camera_aging_test.sh`, `test_cam`, `test_camera_link.sh`,
  `test_dji_camera*.sh`, `dji_cam_crash_log.sh`, `isp_reg_read`,
  `start_cam.sh`, `stop_cam.sh`. These write PWM/OMC/sensor registers.
- **Rule 4** (nothing from a firmware dump): don't copy DJI's camera
  pipeline or ISP tunings. Probe through V4L2 APIs only.

## Reference commits worth re-reading when wiring v0.2

- `72b85f4` — how `core.display`'s SHM screencap worker is pinned to a CPU;
  the PiP compositor should take the same approach to keep the memcpy out
  of a UI thread's way.
- `bf5f7dd` — the INFO sync-on-connect pattern. If `camera_pip` ends up
  exposing its PiP buffer over a stream, use the same framing.
