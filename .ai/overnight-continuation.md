# Overnight continuation brief — screencast throughput (round 3)

**TL;DR of what landed this session (2026-12-02 09:30–10:20 local):**
- Pipelined the bridge: 1 capture thread + 3 MJPEG encoder threads + 1 USB sender, 6 slots, three SPSC queues with one mutex and three condvars.
  **Measured 13 fps → 36 fps sustained at 1080p60 MJPEG q=75** on hardware.
  1080p30 target holds rock solid (28-31 fps over a 30-second test).
- `JDCT_IFAST` saved a few ms per encoded frame on top of that.
- Diagnosed per-plane push_frame counts: on Goggles 3 the GUI is **plane 5 (p5)** and dji_glasses never pushes any other plane. The drone video is composited by a different process entirely, so the "black video" the user reported isn't fixable from here — it needs a hook into that other process. See "video plane" section below.
- Mapped the hardware JPEG encoder path: `libduml_vcodec.so` exports `duss_hal_attach_verislcon_ienc` / `duss_hal_ienc_encfrm` and `/dev/ienc0` is the device node. **This is the real path to 60 fps.** Not started — writeup below.
- Branch `tinkerglass/main-review` at HEAD `a0ddf64` (plus any later commits this session) on `rodrigoniebla-cyber/tinkerglass`.

**Known wedge risk at handoff:** none — tests use `kill -TERM` on the local CLI pid, not perl-alarm, so the WebUSB cleanup runs and the device stays reachable. If `adb devices` ever shows `offline`, power-cycle (AGENTS.md).

Hardware: DJI Goggles 3 connected over USB (the usual single device from `adb devices`).
CPU: 4× Cortex-A55 @ 1.2 GHz — one core's libjpeg-turbo NEON ≈ 34 Mpx/s, which explains why MJPEG tops out around 36 fps at 1080p even with the pipeline fully saturated.

## Environment

```bash
export ANDROID_NDK_HOME=/Users/rodrigoniebla/homebrew/share/android-ndk
export PATH="$HOME/.local/platform-tools:$PATH"
cd /Users/rodrigoniebla/toolya
git pull tinkerglass-fork tinkerglass/main-review
```

Push remote: **`tinkerglass-fork`** (= https://github.com/rodrigoniebla-cyber/tinkerglass). Don't push to `tinkerglass` or `upstream`.

Attribution: `Co-Authored-By: Claude Opus 4.7 <noreply@anthropic.com>`.

## Current measured state

Bridge launched via `tg screencast` (menu launch → dji_services domain, enforcing):

| mode | scale | quality | fps | bandwidth | per-stage |
|---|---|---|---|---|---|
| MJPEG | 1 (1920×1080) | 75 | 33-37 | ~16 MB/5s | cap=27ms, enc=87ms (÷3=29ms effective), snd=1ms |
| MJPEG | 1 (1920×1080) | 50 | 34-37 | ~10 MB/5s | cap=26ms, enc=76ms (÷3=25ms effective), snd=0.3ms |
| MJPEG | 2 (960×540) | 75 | **13** | ~1.8 MB/5s | **cap=75ms** (!), enc=15ms |

Scale=2 is actually SLOWER than scale=1: `downscale_row` in device/core/display/display.c is scalar C (box filter) and dominates. The brief's earlier guess "scale 2/4 probably hits 30-60 fps already" was wrong. If you want fast scale=2, the fix is a NEON downscale on the device side, or move the resize into the bridge/encoder step.

1080p30 held 28-31 fps for 30 seconds straight.

## What to attack next — pick ONE and go deep

### Option A — Hardware JPEG encoder (highest potential, 2-4 h)

**Feasibility CONFIRMED this session.** The probe in `mods/screencast/bridge/hwenc.c` runs successfully from the real `dji_services` SELinux domain under enforcing:

```
hwenc: probe starting
hwenc: ienc attach=0x... detach=0x...; ion attach=0x... detach=0x...
hwenc: duss_hal_initialize ok
hwenc: device_open /dev/ienc0 succeeded (h=0x...); closing
```

No SELinux denials against the mod for `libduml`, `ienc`, `ion`, or `vc_encoder`. Trigger it any time with:
```sh
./tg dev open screencast --args="--hwenc-probe"
adb shell 'cat /data/vendor/tinkerglass/run/screencast/bridge.log'
```

**What it buys:** ~5 ms per 1080p frame instead of ~25 ms effective. Lifts ceiling to 100+ fps. Enables the 60 fps goal.

**Libraries + device node (all confirmed on the running goggles):**
- `/system/lib64/libduml_vcodec.so` — exports:
  - `duss_hal_attach_verislcon_ienc` / `duss_hal_detach_verislcon_ienc`
  - `duss_hal_ienc_encfrm`     — encode one frame
  - `duss_hal_ienc_encrstfrm`  — reset-and-encode
- `/system/lib64/libduml_hal.so` — `duss_hal_initialize`, `duss_hal_device_open/start/stop/close`, `duss_hal_mem_alloc/map/free/sync/get_phys_addr/get_size`, `duss_hal_attach_ion_mem`. Same HAL mods/pcdisplay/bridge/hwdec.c already uses for VC8000D.
- `/dev/ienc0` string resolves inside the HAL (no filesystem node).
- `/dev/ion` is a real crw-rw-rw- node (world-readable).

**Reference binary:** `/system/bin/test_ienc_e2` (68 KB, aarch64 ELF, stripped). Pull with:
```sh
./tg dev shell --permissive 'cp /system/bin/test_ienc_e2 /data/vendor/tinkerglass/log/test_ienc.bin; chmod 666 /data/vendor/tinkerglass/log/test_ienc.bin'
adb pull /data/vendor/tinkerglass/log/test_ienc.bin /tmp/goggles-libs/test_ienc_e2
NDK=/Users/rodrigoniebla/homebrew/share/android-ndk
$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-objdump -d --no-show-raw-insn /tmp/goggles-libs/test_ienc_e2 > /tmp/ienc.dis
```
Source tree inside the binary: `hardware/dji/common/codec/hal/testing/test_ienc/vsi_main.c`.

**Reversed call pattern (reading /tmp/ienc.dis around 0x1d6c..0x2e04):**

```
1. duss_hal_initialize(devs_table)
     x0 = &{{"/dev/ienc0", attach_verislcon_ienc, detach_verislcon_ienc, 0},
           {"/dev/ion0",  attach_ion_mem,         detach_ion_mem,         0},
           {0,0,0,0}, {0,0,0,0}}

2. duss_hal_device_open("/dev/ienc0", NULL /* cfg */, &handle)
     cfg can be NULL (!) — the probe confirmed this works. Config comes later.

3. Per-encode (test_ienc_e2 recomputes these every frame — the HAL treats JPEG as
    a batch operation, not a streaming session):

      struct restart_cfg {       // state_base + 0x508, fills just before start
          void     *input_luma;  // +0x00  (loaded from state+0x48)
          uint32_t  width;       // +0x08  (loaded from state+0x50)
          uint32_t  stride;      // +0x0c  (loaded from state+0x5c)
          uint32_t  height;      // +0x10  (loaded from state+0x38)
          uint32_t  zero;        // +0x14  str wzr
          uint32_t  quality;     // +0x18  (loaded from state+0x568; 0=high, 1=med, 2=low)
      } /* 24 bytes */;
      duss_hal_device_start(handle, &restart_cfg)

   Then:
      duss_hal_ienc_encfrm(handle, &frame_desc)
         // frame_desc is at state_base + 0x530, size ~0x100 bytes.
         // Same shape as pcdisplay/bridge/hwdec.c's FRM_DESC (0x330 bytes there
         // for VDEC's output pictures); for ienc it likely holds:
         //   +0x00..0x20  bookkeeping
         //   +0x20        duss_hal_mem handle for the Y plane (STRM_MEM pattern)
         //   +0x28        pixfmt (NV12=2, IYUV=?, YUV422SP=?)  — from fields `input_format`
         //   +0x30        width
         //   +0x38        height
         //   +0x40        luma stride
         //   +0x50, +0x6c the FRM_VALID_A/B pair hwdec uses: both 0 means empty
         //   output stream buffer handle probably at another descriptor offset
         // Dump /tmp/ienc.dis around 0x27a0..0x28c8 (the mem_alloc/map region) for
         // the exact offsets that get stored.

4. duss_hal_mem_sync(output_stream_buf, dir)  // read-back after encode
5. duss_hal_mem_free, duss_hal_device_close
```

**Buffer allocation**: two mem_alloc + mem_get_phys_addr + mem_map + mem_get_size sequences at 0x2240/0x24e4. First is the input YUV (test strings call the fields `busLuma`, `busCb`, `busCr`, `luma_buf_size`, `chroma_buf_size` — so three allocations for IYUV planes, or two for NV12 Y+interleaved UV). Second is the output stream buffer (`STREAM BUF ALLOC, size, bus_addr, virt_addr`).

**Parameters the reference exposes (`-w`, `-h`, `-e`, `-r`, `-f`, `-q` from test_ienc_e2 strings):**
- `width:%d height:%d` — source size
- `encode_width:%d encode_height:%d` — optional output size (the hw can rescale)
- `input_format:%d` — NV12 (default), IYUV, YUV422SP; **"Pixel format not supported (%d)"** on others
- `quality:%d` — 0=high, 1=medium, 2=low **(three steps only, not 1-100)**

**Input format gotcha:** our shm capture is BGRA, encoder wants YUV. Two paths:
  1. NEON BGRA→NV12 converter in enc_thread (~5 ms at 1080p — cheap). Reference implementation: look at Android's hwc (`frameworks/native/opengl/libagl/convert.cpp` style), or write with `vrshrq_n_u16` for the chroma down-sample.
  2. **Try `/system/lib64/libduml_f2d.so` first** — "f2d" likely means "frame to data" / format conversion. Pull it (same procedure as libduml_vcodec.so above) and `nm -D` for exports. If it has a `duss_f2d_convert` or similar, the HAL does the conversion for us on hardware.

**Implementation plan (do in this order; commit each milestone):**

1. **Extend hwenc.c** with `hwenc_init(w, h, quality)` and `hwenc_encode_nv12(const uint8_t *y, const uint8_t *uv, ...)` entry points. Allocate ion buffers once (persist across frames). Call `device_start` + `encfrm` each frame as the reversed pattern shows. Dump output size and the first 4 bytes (`ff d8 ff e0` = JFIF) to confirm it's a real JPEG. Save one frame to `/data/vendor/tinkerglass/log/hw_frame.jpg`, pull it, open it locally.
2. Only after milestone 1: wire a `--pixfmt=mjpeg-hw` flag that calls a new `enc_thread_hw` variant in the pipeline. Keep sw MJPEG as the default and as the auto-fallback when hw init fails (so the change is safe to ship).
3. BGRA→NV12: start with libduml_f2d.so if it exists; otherwise a NEON scalar converter.

**Cleanroom rule:** AGENTS.md says nothing from a firmware dump in the repo. Function names and ABI signatures are interop (legal, we can use them freely); struct field OFFSETS go into our own typedefs with a comment like "offsets from /system/bin/test_ienc_e2 string literals + PLT call shape at 0x1d6c-0x2e04" — never DJI source. The pulled libraries and test binary live under `/tmp/goggles-libs/` and are **not** committed.

### Option B — Video plane capture ("black video") (big, needs cross-process work)

The user reported HUD overlays on a black video field. Diagnostic (see commit `92aee6c`) logs plane counts; it shows **only p5 pushes frames in dji_glasses**. The drone video is in another process entirely.

Candidates for that other process (walk `ps` output for likely names):
- `/system/bin/dji_glasses_video` or similar
- a camera/HDMI capture daemon
- a dedicated dss composer

Approach: find the process, inject via LD_PRELOAD (similar to what core.display already does), hook its own push_frame or its dma-buf allocator, expose a second shm channel for "video plane". Then make the bridge able to request either plane (extend the shm protocol: `u8 scale, u8 source` — source: 0=GUI, 1=VIDEO, 2=composite).

This is a **multi-session effort**. Only start if Option A lands and there's time.

### Option C — Multi-slot shm (zero-copy encode) (~1 h, ~2 fps upside)

Eliminate the bridge-side memcpy from the shm memfd to the slot's shot.bgra: the server rotates between N=8 shm slots, replies include slot_idx, bridge feeds the encoder a pointer into the shared region. Saves ~5 ms of cap time (27→22 ms).

End-to-end win would be ~2 fps because encode is still the 29 ms bottleneck. **Skip unless Option A is blocked** — the real throughput win is in the encoder.

### Done condition

- **30 fps at 1080p stably**: already achieved today (28-31 fps for 30 s). Commit already landed.
- **60 fps at 1080p stably**: needs Option A (hardware JPEG). Not started.
- If the 60 fps path lands, **STOP** and leave the user a short list of the other screencast polish items that are worth doing next (not a new mod — screencast is itself enough to iterate on):
  - fps-cap option (`--fps` already caps by pacing; a rate-limiter in enc_thread would help on low-end hosts).
  - adaptive quality (drop q from 75 → 50 when bridge sees frame drops client-side).
  - auto-launch from the eyepiece-pc Receive tab (the tab currently expects the user to open the mod from the goggles' More menu first; a Rust-side auto-launch over core.link was mentioned in the ReceivePanel comments and never done).

## Operational guardrails

- **Commit every real iteration** and push to `tinkerglass-fork`. The user approved overnight autonomy for this branch.
- **No perl-alarm**: use `tg screencast ... &` then `kill -TERM $PID; wait $PID`. The bridge handles SIGTERM cleanly; the host CLI's WebUSB cleanup runs; the device stays reachable. The perl-alarm pattern wedged the device in the first session.
- **USB wedge recovery**: only a goggles power-cycle fixes it (AGENTS.md). If `adb devices` shows `offline` and `adb reconnect` doesn't help within 10 s: commit progress, leave a one-line note at the top of this file, reschedule the continuation task 5 h out, and stop. **Don't retry adb in a tight loop.**
- **AGENTS.md absolute rules** (never violate):
  1. Never write `/system`.
  2. Never run DJI self-test scripts (`test_fan*.sh`, `temperature_get_soc.sh`, `sis_test*.sh`, `dji_production_check_*`, `get_temperature.sh`).
  3. Nothing from a firmware dump in the repo (no DJI files, no decompiled code, no device serials or keys).
- **Build + push**: `./tg dev push --experimental screencast` for the bridge, `./tg dev push --experimental core.display screencast` when display.c also changed. The `--experimental` flag is required because the mod lives outside the stable set.
- **Model/effort routing** per `~/CLAUDE.md`: architecture/concurrency/HAL-reverse-engineering tier → opus, high effort.
- **The scheduled task** that fires the next continuation is `screencast-overnight-continuation`. Update the SAME task (`mcp__scheduled-tasks__update_scheduled_task` with its taskId) rather than making a new one. Set `fireAt` to ~5 h after your current moment. Rewrite the prompt with:
  - a one-line summary of what you shipped this session
  - a one-line summary of what blocked you (if anything)
  - everything else in the current prompt, unchanged.
- **Rewrite THIS file** in-place at the end of each session.

## Where the fps actually goes (reference)

End-to-end per frame at 1080p MJPEG q=75, 3-encoder pipeline:

- cap thread: `screencap_fetch` ≈ 27 ms (shm fetch; dominated by the server-side memcpy from DMA framebuffer into the shared memfd — about 15 ms uncached→cached — plus the bridge-side 5 ms copy into the slot).
- enc thread × 3: each `mjpeg_encode_bgra` ≈ 87 ms single-core (down from 58 ms before IFAST; up here because three threads contend for L1/L2). Effective rate = 87/3 ≈ 29 ms.
- send thread: ≈ 1 ms USB.
- Overall: max(27, 29, 1) ≈ 29 ms → ≈ 34 fps. Matches observed.

To cross 60 fps we need a stage under 16.6 ms. Encoder is the lever. Hardware JPEG at ~5 ms gets us there.

## Commits from this session (round 3)

```
eb64788 screencast: hardware JPEG encoder probe (path confirmed)
2e36b31 ai: overnight brief round 3 (pipeline win + hw-encoder breadcrumbs)
a0ddf64 receivepanel: update stale throughput comment after shm/pipeline wins
92aee6c core.display: per-plane frame counts for diagnostics
d051267 screencast: JDCT_IFAST shaves a few ms per encoded frame
0abdab9 screencast: 3-encoder pipeline hits 33-37 fps at 1080p60 MJPEG
730a279 ai: refresh overnight brief with shm win + USB-wedge handling     (previous session)
077e116 screencast: shared-memory capture (4x end-to-end speedup at 1080p) (previous session)
```
