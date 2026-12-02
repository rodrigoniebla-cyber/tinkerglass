# Overnight continuation brief — screencast throughput (round 2)

**TL;DR of the previous session's work:**
- Shared-memory capture (memfd_create + SCM_RIGHTS + filesystem Unix socket) landed and works under enforcing SELinux when the bridge is launched from the goggles' menu. **Measured 3 fps → 13 fps sustained at 1080p60/MJPEG q=75** on hardware; log-only capture (no USB, no encode) hit 52-55 fps.
- MJPEG wire format (pixfmt=3), NEON libjpeg-turbo bundled with the mod, Receive tab decodes MJPEG with createImageBitmap.
- Branch `tinkerglass/main-review` at HEAD `077e116` on `rodrigoniebla-cyber/tinkerglass`.

**Known wedge at handoff:** the device likely went offline from a perl-alarm-killed `tg screencast` test. ADB may show `offline`. **Only a power-cycle fixes this** (AGENTS.md). If adb isn't reachable, check `.ai/overnight-continuation.md` has not been clobbered, write a one-line note telling the user, re-schedule 5h later, and stop. Don't retry adb in a loop.

Hardware: DJI Goggles 3 at serial `987654321ABCDEF`, connected overnight.

## Environment

```bash
export ANDROID_NDK_HOME=/Users/rodrigoniebla/homebrew/share/android-ndk
export PATH="$HOME/.local/platform-tools:$PATH"
cd /Users/rodrigoniebla/toolya
git pull tinkerglass-fork tinkerglass/main-review
```

Push remote is **`tinkerglass-fork`** (= https://github.com/rodrigoniebla-cyber/tinkerglass). Don't push to `tinkerglass` or `upstream` (grom-labs/toolya is unrelated).

Attribution for commits: `Co-Authored-By: Claude Opus 4.7 <noreply@anthropic.com>`.

## Current measured state (last verified in this session)

Bridge launched via `tg screencast` (menu launch → dji_services domain, enforcing):

| mode | scale | quality | fps shown | bandwidth |
|---|---|---|---|---|
| MJPEG | 1 (1920×1080) | 75 | ~13 | 5.4 MB/s |
| *(scale 2/4 not re-measured after shm landed; test next)* | | | | |

Capture-only via `-L` (no USB, no encode) at scale=1 in permissive: **52.75 fps**.
Same test in enforcing (via menu-launched bridge, SELinux proper): **13 fps end-to-end**.

**Gap to explain:** capture-only 52 fps vs end-to-end 13 fps. The encoder is ~15ms/frame at 1080p NEON, USB ~5ms at 200 KB. That leaves ~55ms unexplained per frame. Candidates:
  1. The bridge's main loop serializes capture → encode → send; while USB is sending, the shm read is blocked. Fix: double-buffer at the bridge with a worker thread per stage.
  2. core.display's worker thread runs `shm_serve_client` on the SAME thread as the GUI worker — a capture takes ~15ms in that thread and blocks other work. Fix: spawn a worker per shm client.
  3. SELinux audit might be slowing cross-domain socket IO. Check `dmesg | grep avc`.

## What to attack next, in order

### 1. Verify & measure the shm path first

Before new work, confirm the baseline is still there:

```bash
./tg screencast --scale=1 --fps=60 --pixfmt=mjpeg --quality=75 --out=/tmp/x.mjpeg &
# Let it run ~10 s, Ctrl-C
adb shell 'cat /data/vendor/tinkerglass/run/screencast/bridge.log | tail -5'
# Expect: "screencap-shm: connected (max=1920x1080)"  then  "cast: 65 frames in last 5s"
```

If `connect: Permission denied` appears, the shm path lost (SELinux denied again). `./tg logs --since=session --grep=avc` to find the denial; the fix is likely a label mismatch on the socket (should inherit the run-dir label, but the server's `chmod(0666)` may not be enough if the TYPE label is wrong). Last-resort: fall back to the file path and move to #4.

Test scale=2 (960×540) and scale=4 (480×270) end-to-end too — they likely hit 30-60 fps already since the per-frame memcpy is much smaller.

### 2. Double-buffer the bridge pipeline (the likely 13→50 fps win)

The current loop in `mods/screencast/bridge/screencast_bridge.c` session() runs:
```
screencap_fetch -> mjpeg_encode_bgra -> send_frame
```
serially per iteration. At 1080p that's ~15ms shm + ~15ms encode + ~5ms USB = ~35ms = 28 fps ceiling if perfectly serial. We see 13 fps so there's probably extra copy or waiting.

Add a producer-consumer split: one thread does shm fetch into buffer A, another thread encodes buffer A → JPEG B, the main thread ships JPEG B over USB. Three threads, two ring slots. Shouldn't need more.

Keep it simple — a single-producer / single-consumer ring of 3 slots, each carrying `{ shot_t, jpeg_buf }`. Use `sem_t` or a pthread_mutex + condvar.

### 3. VIDEO0 plane hook (the "black video" fix the user reported)

The user's screenshot showed HUD overlays on a black video field — current screencap only captures the GUI plane (`core.display`'s `push_frame` detour tracks only the GUI). Fix: add a parallel `push_frame` detour for the VIDEO0 plane. Expose through a new SHM channel or an additional reply header. See `mods/screencast/README.md` "v0.2 plan" and the previous handoff brief fragments in `scratchpad/screencast-v02-brief.md` of the last session.

The cleanest extension to the current shm protocol: add a `source` byte to the per-frame request (`u8 scale + u8 source + u16 reserved`), where source: 0=GUI, 1=VIDEO0, 2=composite. Server picks the right plane; client doesn't need new wiring beyond a new request-building function.

### 4. If shm is working and double-buffer pushed us past 30 fps, chase the hardware encoder

Verisilicon VC8000E / H.264:
  * High-level API lives in `/system/lib64/lib_vc_encoder.so` (symbols: `VCEncInit`, `VCEncSetCodingCtrl`, `VCEncSetRateCtrl`, `VCEncStrmStart`, `VCEncStrmEncode`, `VCEncStrmEnd`, `VCEncRelease`).
  * H.264 lower-level at `/system/lib64/lib264_drv.so` (J1 driver for `/dev/codec-h264e`).
  * Reference header: `https://github.com/VeriSilicon/vpe/blob/master/sdk_inc/VC8000E/software/inc/hevcencapi.h` — **proprietary, do NOT vendor**. Read for interop and define cleanroom-rewritten structs/function pointers in `mods/screencast/bridge/hwenc.c`. The TAppEncoder at `/system/bin/TAppEncoder` is a working user of the same API.
  * Model its shape on `mods/pcdisplay/bridge/hwdec.c` (which uses the Verisilicon VC8000D decoder the same way with documented struct offsets from binary analysis).

### 5. If all three land and 1080p30+ is stable, STOP

Leave the user a 3-item candidate list of other mods to pick — don't pick one blind:
  * `mods/background` — background image during disconnect
  * `mods/sounds` — audio feedback (chimes, etc.)
  * `mods/template` — scaffolding for new mods
  * `mods/pcdisplay` — PC→goggles direction; may have perf gains from the shm work too

## Operational guardrails

- **Commit every real iteration** and push to `tinkerglass-fork`. The user approved overnight autonomy for this branch.
- **USB wedge recovery**: only a goggles power-cycle fixes it (AGENTS.md). If `adb devices` shows "offline" and `adb reconnect` doesn't help within 10s, commit progress, write a note in `.ai/overnight-continuation.md`, and schedule the next continuation 5 hours out. Don't retry adb in a tight loop.
- **Perl-alarm kill pattern** — when timing a `tg screencast` test, `perl -e 'alarm(N); exec(...)'` works, but a SIGALRM kills the client without a QUIT so WebUSB cleanup doesn't run on the host side. Prefer: start CLI in background, `sleep N`, `kill` the CLI with SIGTERM (the CLI handles that), then wait for exit. Or implement a `--duration=N` flag on `tg screencast` that self-exits cleanly after N seconds.
- **AGENTS.md absolute rules** (never violate):
  1. Never write `/system`.
  2. Never run DJI self-test scripts (`test_fan*.sh`, `temperature_get_soc.sh`, `sis_test*.sh`, `dji_production_check_*`, `get_temperature.sh`).
  3. Nothing from a firmware dump in the repo (no DJI files, no decompiled code, no device serials or keys).
- **Model/effort routing** per `/Users/rodrigoniebla/CLAUDE.md`: this is architecture/concurrency/migrations-tier work → opus, high effort.
- The **scheduled task** that fires you is `screencast-overnight-continuation`. Update the SAME task (`mcp__scheduled-tasks__update_scheduled_task` with its taskId) rather than making a new one. Set `fireAt` to 5 hours after your current moment. Rewrite the prompt with:
  - a one-line summary of what you shipped this session
  - a one-line summary of what blocked you (if anything)
  - everything else in the current prompt, unchanged.
- **Rewrite THIS file** in-place at the end of each session with your updated findings/ceilings/next-step.

## Session done condition

Task is done when `tg screencast --scale=1 --fps=30 --pixfmt=mjpeg --quality=75 --out=/tmp/x.mjpeg` sustains **≥30 fps stably for 30+ seconds** on hardware. Then commit, push, update this brief, and move to the VIDEO0 plane hook.

The user's hard goal is 1080p60. 1080p30 is acceptable. Lower-than-goal is still a ship-able intermediate as long as the user has something better than today.
