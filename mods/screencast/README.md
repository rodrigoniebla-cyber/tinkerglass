# Screen Cast

Stream the goggles' screen to a PC over USB.

Paired with [PC Display](../pcdisplay): both sides share the tinkerglass video
USB interface and only one can run at a time. The web panel bundled with this
mod exposes both directions in one tabbed view — Screen Cast (goggles → PC)
and PC Display (PC → goggles) — so you don't have to flip between two panels.

## What it shows

**v0.1 (this release):** the goggles' **GUI plane** — DJI's menus, the HUD,
tinkerglass overlays — at up to 30 fps, in BGRA. The drone's video (the
VIDEO0 plane) is not yet included: its buffers aren't exposed by
`core.display` today. See the plan below.

**v0.2 (next):** add the VIDEO0 plane with a new `push_frame` hook in
`core.display`, composite GUI over video, and encode with hardware H.264
through `/dev/codec-h264e`.

## How it works

```
   core.display ── screencap.req/.bgra ──► screencast_bridge
                                             │
                                  4-byte length prefix framing
                                             ▼
                                      tgv USB interface (ep1/ep2)
                                             ▼
                                   tg screencast | Panel.svelte
```

- `screencast_bridge` runs in the stock UI's domain (`dji_services`), outside
  `dji_glasses` itself. It never takes the display — the goggles keep showing
  what they were showing. It writes only its own `$TG_RUN_DIR`.
- The wire format is in [bridge/bridge.h](bridge/bridge.h). A record is a
  4-byte big-endian length prefix followed by a 4-byte ASCII tag and a
  type-specific body. For v0.1:
  - PC → goggles: `HELO`, `PING`, `QUIT`
  - goggles → PC: `INFO`, `FRAM`, `PONG`, `DONE`

## Running

On the Mac / PC:

```bash
tg screencast                       # opens an ffplay window
tg screencast --scale=4 --fps=30    # smaller, faster
tg screencast --out=capture.raw     # save raw BGRA for later
tg screencast --send                # the other direction: PC → goggles (hint)
```

Decode the raw file afterwards:

```bash
ffplay -f rawvideo -pixel_format bgra -video_size 960x540 -framerate 15 capture.raw
```

Or open the web app, connect, and pick **Screen Cast** in the mods panel.

## Settings

| Key | Default | Range | Meaning |
|---|---|---|---|
| `scale` | `960x540` | `1920x1080` / `960x540` / `480x270` | Capture size. Smaller is faster and uses less bandwidth. |
| `fps`   | `15`      | `1..30` | Target frame rate. BGRA at 1920x1080 and 30 fps exceeds USB 2.0; drop to 960x540 or lower. |

## Notes

- Conflicts with [pcdisplay](../pcdisplay): both claim the tinkerglass video
  interface. Only one can run at a time.
- No head tracking in v0.1 (nothing on the PC asks for it yet).
- No audio. The goggles have no mic path we would use here.

## v0.2 plan

- Add a `push_frame` detour for the VIDEO0 plane in `core.display`, parallel
  to the existing one for the GUI plane. Expose the last pushed buffer via
  a new screencap channel for the video plane.
- `hwenc.c`: mirror pcdisplay's `hwdec.c`, but for `/dev/codec-h264e` through
  `libvenc_util.so` / `libhevc_enc.so`. Target H.264 baseline at 10–40 Mbit/s.
- Switch the payload to Annex-B (`pixfmt = 2`). Decode on the host with
  WebCodecs (web app) or ffmpeg (CLI).
