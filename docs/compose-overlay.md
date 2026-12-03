# core.display::compose_overlay — design options

**Status:** design-only. No code here yet. This doc exists so that when
the three recon probes have run on hardware and we know the Real View
sensor path, we can pick an implementation without spending a session
re-deriving the trade-offs.

## What we need

The `camera_pip` mod wants to put a picture-in-picture rectangle of
the outward-facing camera onto the GUI plane while DJI's UI is
running. "Compose" here means: get a buffer onto the display at a
chosen rect, at a chosen size, without fighting DJI's own
compositor and without dropping frames on the main plane.

`core.display` already owns the one touchpoint we have on the GUI
plane (`duss_hal_display_push_frame` is interposed there — see
`device/core/display/display.c`). Any `compose_overlay` entry point
is a new API on that same surface: given a plane id, a destination
rect, and a frame buffer, deliver one frame to the display per call.

## Option 1 — Plane injection via `duss_hal_display_push_frame`

Call the real `g_real_push_frame` with our own buffer on a plane
other than the GUI plane. DJI's hardware composer blends it with
the GUI plane and the drone video plane.

**Pros**
- Minimal CPU: zero-copy from the capture ring to the display
  controller; the HWC does the blending.
- Independent of the main UI's frame cadence. The GUI plane keeps
  its own rate; our PiP plane runs at the camera's rate (likely
  30 fps while GUI runs at 90/100 Hz).
- Already-interposed function: we have the symbol, we have
  `g_real_push_frame`.

**Cons**
- We don't yet know which plane ids are available to a third party.
  stock DJI uses at least plane 0 (video) and plane 5 (GUI);
  anything else might be reserved for the OSD renderer or might
  need `duss_hal_display_set_blending` to come online.
- Requires calling `blending_set` with a sane alpha/rect config.
  `core.display` has the typedef (`typedef int (*blending_set_fn)
  (void *disp, signed char plane, void *cfg);`) but not the cfg
  layout. One more hardware session to dump the cfg struct DJI
  passes on a known plane.
- Risk: pushing to a plane DJI doesn't expect could lock the
  display controller. Mitigate by first observing which planes stay
  idle across a stock boot.

**Unlock prerequisites**
- camera_probe output (which subdev is Real View)
- One stock-boot session of `/proc/<pid>/maps` + `strace` on
  `duss_hal_display_push_frame` to see which planes the UI ever
  pushes to, and which stay unused.

## Option 2 — GUI-buffer blit from `core.display`'s SHM worker

Grab the GUI's scanout buffer in `core.display` (it already does
this for screencast, see the "screencap" worker), blit our PiP
pixels into the destination rect, let the modified buffer flow
through `duss_hal_display_push_frame` to the display.

**Pros**
- One plane, no hardware-composer unknowns. If the GUI buffer is a
  known format (BGRA8888 at a known stride), the blit is 10 lines
  of C.
- `core.display` is the natural home for it; the SHM worker already
  maps the framebuffers (`pick_buffer`, `find_framebuffers`).
- We know this worker works at 1080p — the comment at line ~655 of
  display.c notes it was tuned for that.

**Cons**
- Every PiP frame costs a full-rect CPU blit (not just the PiP
  rect: we'd need to re-blit the stock GUI for frames we modified,
  because otherwise our PiP rect is sticky across frames). 2 MiB
  per 1080p frame is... fine at 30 fps, tight at 90 fps.
- Changes what DJI's UI "sees" on scanout. If any DJI check reads
  the framebuffer back (seems unlikely but possible), our PiP
  looks like UI content.
- Couples the PiP to the GUI frame cadence. A 30 fps camera still
  pushes at 90/100 Hz because the GUI does; each pushed frame
  repeats the last PiP, which is correct, but we're memcpy'ing the
  PiP rect 90 times a second for a 30 fps source.

**Unlock prerequisites**
- camera_probe output.
- The GUI buffer's stride and pixel format — read from `pick_buffer`'s
  current memory object at runtime, log it, done.

## Option 3 — Ask DJI's Real View pipeline to render to a second surface

The goggles already know how to render the outward camera at user
request ("Real View" button). If we can send the DUML command that
turns Real View on but target a second display surface we control,
DJI does all the work and we just position the result.

**Pros**
- Zero capture, zero blit, zero composition code on our side —
  DJI's own pipeline does it.
- Likely to Just Work because the stock UI already does the exact
  thing (opening Real View) without destabilizing anything.

**Cons**
- Needs DUML-opcode discovery for both "start Real View" and
  "target surface X". `duml_probe` finds the endpoint; identifying
  the opcode is a separate strace session.
- Second surface may not exist — stock Real View probably reuses
  the main GUI plane. If it does, we can't have both at once; the
  mod becomes "big-picture-in-picture replaces the GUI" rather
  than "PiP corner".
- Depends on DJI's internal state machine; a firmware update could
  change the opcode and silently break the mod.

**Unlock prerequisites**
- duml_probe output (which daemon owns the Real View opcode).
- A second strace session while toggling Real View on/off from the
  stock menu, to capture the frame layout.
- Validation that the surface target is parameterizable, not
  hard-coded to the main plane.

## Recommendation (subject to probe output)

If `camera_probe` plus a plane-usage trace shows at least one plane
that the stock UI never pushes to (e.g. plane 1 or 2 is idle
throughout a stock boot), **Option 1 wins**: the HWC was designed
for multi-plane overlays, and the CPU cost of Option 2 adds up
across a long session.

If every plane is in stock use, fall back to **Option 2** (blit
into the GUI buffer). The CPU cost is tolerable for a 30 fps PiP
on a 1080p 90 fps panel, and `core.display` already owns the
plumbing.

**Option 3** is appealing but higher-risk: the opcode and surface-
targeting assumption could be wrong, and even if right it ties us
to DJI's Real View state machine. Defer unless Options 1 and 2
both fall through.

## Draft API shape (not implemented)

```c
/* Add to TG_SERVICE_DISPLAY in device/sdk/tg.h, bumping TG_DISPLAY_VERSION
 * to 3. The getter stays the same; this is additive. */

typedef struct tg_display_overlay_api {
    /* Render `buffer` (BGRA8888, `stride` bytes/row) at `rect` on the
     * display. Called per the mod's own cadence; the implementation may
     * batch or drop frames to keep the main plane on time. Returns 0 on
     * queued-for-scanout, negative on busy/refused. */
    int (*push)(int plane_id, const struct { int x, y, w, h; } *rect,
                const void *buffer, int stride);
} tg_display_overlay_api;
```

Only shape, not final: `plane_id` may become an opaque handle
allocated by `core.display` so mods don't have to know the HWC
plane numbers. The rect may need double-buffering args for tearing
avoidance.

## What to do first on hardware

1. Run `camera_probe` and identify the Real View subdev.
2. Boot stock DJI, `strace` the UI process' calls to
   `duss_hal_display_push_frame`, record which plane ids ever
   appear. 10-second trace is plenty.
3. If any plane id is absent from the trace, Option 1 is the
   recommended path; otherwise Option 2.
4. Only if 1 and 2 both fall through: run `duml_probe` twice while
   toggling stock Real View on and off; look for the opcode in the
   diff, then evaluate Option 3.

Pick, add `compose_overlay` to `tg_display_api` (bump to version
3), implement in `device/core/display/display.c`, wire
`camera_pip` to call it.
