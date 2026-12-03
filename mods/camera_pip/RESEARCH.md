# camera_pip — what v0.1 is and what v0.2 needs

**Status:** v0.1 is a scaffold. It builds, loads, registers a menu entry and
reads its config. It does **not** yet capture camera frames or composite
them. v0.2 needs the following.

## What we found on the Goggles 3

- `/dev/media0` plus `/dev/v4l-subdev{3..23}` and `/dev/video{1..20}` —
  the camera + ISP exposed through the standard Linux media framework.
- Named subdevs (from `/sys/class/video4linux/*/name`):
  - `snsr_intf0` — **the sensor interface** (the outward-facing camera).
  - `pattern_gen1`, `pattern_gen2` — pattern generators.
  - `mipi_tx`, `vtx` — MIPI/video transmitter paths.
  - `hum_enc` — appears to be a user-mode encoder bridge.
  - `vis` — visual/display subdev.
- Video nodes of interest:
  - `video1 (vdev<rin>)` — raw input.
  - `video2 (vdev<yin>)` — Y input.
  - `video3 (vdev<bout0>)`, `video10 (vdev<cout1>)`, `video15 (vdev<vout0>)`,
    `video20 (vdev<dout>)` — various output paths.
- DJI's own binaries: `dji_camera3`, `start_cam.sh`, `cam_dt_cmdline`.
  These own the camera on stock boot. We **must not** fight them — tinkerglass
  runs alongside DJI's UI, not instead of it.

## What v0.2 needs to work

1. **Identify the Real View sensor.** Probe each `v4l-subdev` with
   `VIDIOC_SUBDEV_G_FMT` (read-only) and match by resolution + format.
   The Goggles 3 outward-facing camera is monochrome-ish wide-angle; the
   drone's air-unit feed comes in on a different path.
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
