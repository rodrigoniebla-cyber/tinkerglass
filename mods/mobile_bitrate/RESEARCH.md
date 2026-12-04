# mobile_bitrate — what v0.1 is and what v0.2 needs

**Status:** v0.1 is a scaffold. It builds, loads, reads the config and
registers a menu entry. It does **not** yet change the encoder bitrate.

## What we found on the Goggles 3

- **No sysfs encoder path.** No `/sys/class/vcodec/*`, no
  `/sys/kernel/debug/vpu`. The live-view encoder bitrate isn't exposed as
  a knob at the kernel level.
- **`TAppEncoder`** is present at `/system/bin/TAppEncoder` — the HEVC
  reference encoder binary name, suggesting the Verisilicon HEVC encoder
  family. But it's a test tool, not the live-view path.
- **`zv900_app_liveview_test.sh`** — the live-view test script. AGENTS.md
  rule 2 forbids running it (it writes PWM/OMC registers), but reading it
  is fine and should reveal the service name and the parameter.
- **`dji_main`**, **`dji_cst`**, **`dji_agent`**, **`dji_hal`** are the
  likely owners of the live-view pipeline. The drone-side encoder bitrate
  is almost certainly controlled over **DUML** between the goggles and
  the air unit.

Conclusion: changing the live-view bitrate means sending a DUML command
that the air unit's video encoder listens to. The stock menu almost
certainly has a bitrate selector that we can sniff to learn the opcode.

## What v0.2 needs

1. **Sniff the stock bitrate menu.** On a session where the DJI UI is up,
   watch `tg-usbd` or the DUML link while the stock bitrate slider moves,
   then compare before/after captures to isolate the opcode + payload.
   `./tg logs --all --grep=duml` is the starting point; adding a DUML
   logger to `core.link` for this one session is probably worth it.
2. **Confirm the payload.** DUML commands are `[cmdset][cmdid][payload]`.
   The video-encoder cmdset lives in the air-unit's `0x00` / `0x08`
   families. Payload is likely `{ bitrate_kbps: u32 }` little-endian.
3. **Pick a send path.** Three options:
   - Ask `core.link` to send the DUML frame (cleanest; no new USB
     ownership).
   - Call `dji_cst`'s IPC API directly (needs reverse engineering).
   - Interpose the menu writer in `dji_glasses` (brittle, breaks on
     firmware updates).
4. **Rate-limit changes.** The air unit might not love 10 bitrate changes
   per second from a scrubbing slider. Debounce in C before sending.

## AGENTS.md map

- **Rule 1** (no `/system` writes): we never touch `/system`.
- **Rule 2** (no DJI self-test scripts): **do not run**
  `zv900_app_liveview_test.sh`, `zv900_timing_switch_test.sh`,
  `test_gui_widgets.sh`. Reading them for recon is fine.
- **Rule 4** (nothing from a firmware dump): the opcode, once found, can
  be referenced in-code but no firmware bytes get committed.

## Open questions before v0.2 is worth starting

- What DUML cmdset/cmdid changes the encoder bitrate? (Needs sniffing.)
- Is the air unit's range really 5–80 Mb/s, or does the stock UI cap it
  lower on Goggles 3?
- Does changing it live cause a key-frame flush? If so, the UI should
  show a brief "re-syncing" indicator.
