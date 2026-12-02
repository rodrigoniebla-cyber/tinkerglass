# Overnight continuation brief — screencast throughput

The user, rodrigoniebla, is working toward **stable 1920×1080 at 30-60 fps** on the DJI Goggles 3 screencast path over USB 2.0. Hardware is connected overnight at goggles serial 987654321ABCDEF, over ADB. The outgoing session committed the following to **`rodrigoniebla-cyber/tinkerglass`** on branch **`tinkerglass/main-review`** (HEAD 4c5f6c9 as of this handoff).

Pick up from HEAD. Don't recreate anything that already exists. The user already approved autonomous commits and pushes to that branch.

## What's shipped

1. **MJPEG wire format** (pixfmt=3): per-frame JPEG at configurable quality. Protocol v2.
2. **NEON libjpeg-turbo 3.0.4** statically linked into the mod (prebuilt .a at `mods/screencast/bridge/third_party/libjpeg/prebuilt/aarch64/libjpeg.a`, ~280 KiB after `-Wl,--gc-sections`). `libs: ["m"]` only — no DT_NEEDED on libjpeg.
3. **`staticlibs` support** in `host/cli/src/build.ts` + `BuildUnit` for shipping prebuilt archives with a mod.
4. **HELO want_pixfmt** honoured by the bridge: web clients can request MJPEG without re-launching.
5. **Receive tab decodes MJPEG** in `host/eyepiece-pc/web/src/lib/components/ReceivePanel.svelte` via `createImageBitmap + drawImage`. Added format/quality selectors.
6. **core.display micro-opts**: `/proc/self/maps` cached across screencap calls; uncached-fb memcpy to a bounce buffer before `write()`.
7. **`tg aio`** opens one Chrome `--app` window at eyepiece-pc's web UI (loads this tree's build via `EYEPIECE_WEB_DIR`).

## Measured ceilings (end-to-end on hardware, MJPEG, quality=75)

| Scale | Resolution | Shown fps | Bandwidth |
|---|---|---|---|
| 1 | 1920×1080 | ~3 | 0.8 MB/s |
| 2 | 960×540 | ~8-9 | 0.5 MB/s |
| 4 | 480×270 | ~11-13 | 0.2 MB/s |

**None of the ceilings are USB-bound.** Verify this with `/vendor/tinkerglass/current/mods/screencast/bin/screencast_bridge --scale=1 --fps=60 -L` (capture-only, no USB, no encode) — you'll see the same ~3 fps at 1080p.

## Diagnosed root cause

Profiled on device with `clock_gettime` straddling the memcpy and write() inside `screencap()` in `device/core/display/display.c`:

```
screencap profile: memcpy=17394 us, write=79603 us   # scale=1
screencap profile: memcpy=6082 us,  write=391518 us
screencap profile: memcpy=6224 us,  write=110625 us
```

The `write()` of 8.3 MiB to `/data/vendor/tinkerglass/run/display/screencap.bgra` is the dominant cost: **80-390 ms per 1080p frame.** `/data` is `ext4 on /dev/block/by-name/userdata` (eMMC flash) mounted `data=ordered,nodelalloc,discard`. `nodelalloc` forces synchronous block allocation on every truncate/write. **No amount of encoder speed matters until this is fixed.**

**mmap(MAP_SHARED) + msync(MS_ASYNC) was tried and did NOT help** (same ~3 fps). The mmap approach was reverted in the current HEAD; don't retry it.

Writable tmpfs mounts (/tmp, /mnt) are blocked by SELinux from the `dji_glasses` domain — adb-shell `echo > /tmp/x` fails with EACCES. So the filesystem is a dead end.

## The fix for next session: shared memory via memfd_create

Replace the file-based BGRA handoff with an in-RAM shared mapping, sync'd via a tiny Unix-socket control plane.

### Protocol sketch

1. `core.display` opens a Unix abstract or filesystem-path listening socket at `<run>/display/screencap.sock` once at init.
2. When a client (the bridge) connects:
   - `core.display` creates a memfd with `memfd_create("screencap", MFD_CLOEXEC)`.
   - `ftruncate(memfd, FRAME_SIZE)` (sized for the largest scale the client will ever ask).
   - `mmap(... MAP_SHARED, memfd, 0)` on `core.display`'s side.
   - Sends the memfd over the socket via `SCM_RIGHTS`, along with a small control header (w/h/scale).
   - Bridge receives the fd, `mmap`s it.
3. Per-frame loop:
   - Client sends a one-byte request on the socket (`sendmsg` with scale/flags, non-blocking if possible).
   - `core.display`'s worker reads it, runs the existing capture into the mmap'd region (just `memcpy` from framebuffer).
   - Replies with a 4-byte `frame_id` ack on the socket.
   - Client memcpy-reads the memfd (or uses it directly) — zero file I/O.

This eliminates the ext4 writes entirely. Expected ceiling after this fix: memcpy throughput on the SoC (~1-2 GB/s) ⇒ 1080p60 is easily feasible from the capture side alone; the remaining bottleneck becomes JPEG encode (~15 ms/frame at 1080p with NEON turbo = 66 fps ceiling).

### SELinux notes

- `dji_glasses` (core.display) and `dji_services` (bridge) are different domains. Check what both can do with `unix_stream_socket` and `anon_inode`. The Verisilicon hub (`tinkerglass_hub`) already uses a Unix socket between these domains, so the pattern works.
- If `memfd_create` is denied, fall back to `ashmem_create_region` on Android (same mechanism, older). `/dev/ashmem` is device-tree-standard on these builds.
- `SCM_RIGHTS` for fd passing works between domains that have `fd use` for each other. Hub traffic again proves this works.

### Code sketch

Add in `device/core/display/display.c`:
```c
#include <sys/socket.h>
#include <sys/un.h>
#include <linux/memfd.h>

static int g_cap_sock = -1;
// … on tg_mod_init, bind an abstract socket at "\0tinkerglass_screencap"
// … spawn a thread that accepts, memfd_create's, sends fd, services requests
```

Add the matching read in `mods/screencast/bridge/screencap.c` (or a new `screencap_shm.c`). Keep the old file-based path for backward compatibility behind a probe — try the socket first, fall back if ENOENT.

## Other work the user asked for, in order

1. **VIDEO0 plane capture.** The user's screenshot showed a black center with HUD overlays — current screencap only captures the GUI plane. Fix: parallel `push_frame` detour for the VIDEO0 plane in `device/core/display/display.c`, exposed as a sibling `screencap-video.{req,bgra,err}` channel. See the handoff brief in the `/private/tmp/claude-501/*/scratchpad/screencast-v02-brief.md` of the outgoing session (and the README at `mods/screencast/README.md`'s "v0.2 plan" section) for more.
2. **Hardware H.264/HEVC via lib_vc_encoder.so** (Verisilicon VC8000E). Symbol survey from the outgoing session:
   - `lib_vc_encoder.so` has the high-level `VCEnc*` API (VCEncInit, VCEncSetCodingCtrl, VCEncSetRateCtrl, VCEncStrmStart, VCEncStrmEncode, VCEncStrmEnd, VCEncRelease).
   - Reference header at `https://github.com/VeriSilicon/vpe/blob/master/sdk_inc/VC8000E/software/inc/hevcencapi.h` — proprietary ("confidential and proprietary"), so DO NOT vendor. Read for interop, define matching structs cleanroom under `mods/screencast/bridge/`.
   - `lib264_drv.so` opens `/dev/codec-h264e`; underlying driver is J1 (Hantro H.264 IP). TAppEncoder at `/system/bin/TAppEncoder` is the HM reference and a working user of the API.
3. **If these all land**, move on to other mods — but **stop and leave the user a short list of candidates rather than picking blind.** The user has not named a next mod. Candidates in the tree: `mods/background`, `mods/sounds`, `mods/pcdisplay`, `mods/template`.

## How to run + verify

```bash
# Build everything (needs ANDROID_NDK_HOME at /Users/rodrigoniebla/homebrew/share/android-ndk)
export ANDROID_NDK_HOME=/Users/rodrigoniebla/homebrew/share/android-ndk
export PATH="$HOME/.local/platform-tools:$PATH"

cd /Users/rodrigoniebla/toolya
./tg dev build --experimental
./tg dev push --experimental

# Capture-only microbench on device (no USB, no encode)
adb shell 'pkill -9 -f screencast_bridge; export TG_RUN_DIR=/data/vendor/tinkerglass/run/screencast; /vendor/tinkerglass/current/mods/screencast/bin/screencast_bridge --scale=1 --fps=60 -L'

# End-to-end measurement from Mac
perl -e 'alarm(12); exec("./tg", "screencast", "--scale=1", "--fps=60", "--pixfmt=mjpeg", "--quality=75", "--out=/tmp/x.mjpeg")'
ls -la /tmp/x.mjpeg
adb shell 'cat /data/vendor/tinkerglass/run/screencast/bridge.log | tail -10'
```

## Operational notes

- **Don't push to tinkerglass-org/* remotes.** Only to `tinkerglass-fork` (= `rodrigoniebla-cyber/tinkerglass`).
- Commit every iteration (the user approved autonomy). Use `Co-Authored-By: Claude Opus 4.7 <noreply@anthropic.com>` on commits.
- If USB wedges, `adb devices` returns offline/absent → power-cycle the goggles (nothing else fixes it). The user may not be awake to do this; schedule a wakeup for later and move to other work if blocked.
- If the device goes offline mid-build and doesn't come back after `adb kill-server && adb start-server`, treat as blocked, commit progress, document in a new scheduled-tasks note, and schedule another attempt 5h out.
- The existing scheduled task is `screencast-overnight-continuation` — update it rather than making a new one each cycle. Each run should leave the next scheduled before the limit might hit.
- The user's own `/Users/rodrigoniebla/.claude/CLAUDE.md` defines model routing. The user wants OPUS at high effort for this work (it's an "architecture / concurrency / migrations"-tier task).

## Session done conditions

The task is done when a `tg screencast --scale=1 --fps=30 --pixfmt=mjpeg --quality=75 --out=/tmp/x.mjpeg` run sustains **>=30 fps stably** for 30+ seconds (or MJPEG at 540p60 sustained). At that point, commit, push, update this brief with the new numbers, and move to the VIDEO0 plane work. The user's hard ceiling is 60 fps at 1080p; 30 fps is acceptable.
