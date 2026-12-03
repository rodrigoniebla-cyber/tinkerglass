# Resume plan for the tinkerglass mods work

This file is read by a scheduled cloud agent at each 5-hour window reset.
If you (human) are reading this and want to pick up by hand, start a
local Claude Code session in this repo and say "resume tinkerglass"; the
memory files have the same plan plus the local-only hardware rule.

## Hard rules (binding on every agent and subagent)

1. **Only the user touches the physical DJI Goggles 3.** Never run `./tg adb`,
   `./tg dev push`, `./tg dev shell`, `./tg dev key`, `./tg start`,
   `./tg boot`, `adb` directly, or anything that reaches the device.
   Forks and subagents never touch it either. Host-side work only.
2. **Push to `tinkerglass-fork` remote (rodrigoniebla-cyber/tinkerglass)** —
   branch `tinkerglass/main-review`. Never push to `origin`
   (rodrigoniebla-cyber/toolya), `tinkerglass` (tinkerglass-org upstream),
   or `upstream` (grom-labs).
3. **Commit attribution**: `Co-Authored-By: Claude Opus 4.7 <noreply@anthropic.com>`.
   PR attribution: `🤖 Generated with [Claude Code](https://claude.com/claude-code)`.
4. **DoD gate** before each push:
   ```sh
   pnpm typecheck
   pnpm test          # 64 vitest + the node:test suite
   (cd host/web && npx svelte-kit sync && npx svelte-check --tsconfig ./tsconfig.json)
   (cd host/web && ../../node_modules/.bin/tsc -p src/service-worker/tsconfig.json)
   ./tg dev build     # non-experimental must stay under 1536 KB
   (cd host/eyepiece-pc && cargo check -p eyepiece-pc)
   ```
   `cargo test` and `cargo build` fail on the author's macOS from a
   pre-existing ScreenCaptureKit SDK mismatch. On the cloud agent's
   Linux container both may well pass — if they do, use them; if they
   fail for an unrelated reason, don't fight it.
5. **Measure the 5-hour session window, not context.** Check with
   `mcp__ccd_session_mgmt__get_usage`. Stop at ~85-90% of the window.

## Where we are at head `09916c3`

10 commits landed on `tinkerglass/main-review` in the 2026-12-02
working block. The latest set:

| Commit | What |
|---|---|
| `09916c3` | eyepiece-pc: marketplace_install HTTPS + sha256 verify |
| `bfd8583` | font_engine: data-side atlas loader (v0.1.1) |
| `62b4cf5` | eyepiece-pc: updater_check real reqwest/rustls fetch |
| `4c28a4b` | docs/next-session.md (how to run the probes on hardware) |
| `75a61a4` | wifi agent host test + safety.md notes |
| `1c978d6` | pcdisplay test gate (macOS) + root test glob |
| `4595406` | tg dev probe points at the on-device probes |
| `eab5193` | font_probe + duml_probe |
| `4d87b10` | camera_probe |
| `0dd00a5` | wifi_agent (real insmod + wpa_supplicant + udhcpc) |

## Host-side work queue (pick 2–4 per window, in rough order)

### A. ed25519 signature verification in `marketplace_install`
- Add `ed25519-dalek = "2"` to `host/eyepiece-pc/crates/eyepiece-pc/Cargo.toml`.
- Extend `InstallRequest` with `signature: String` (hex of the 64-byte
  signature over the bundle's sha256 hex, lowercased).
- Bake in a placeholder PEM public key as a module constant with a
  clear comment that it must be replaced before any release.
  Alternative: read the key from `EYEPIECE_RELEASE_PUBKEY` env var at
  startup and refuse installs if unset.
- Verify the signature on the sha256 hex AFTER the stream finishes and
  the computed hash matches the declared one. Fail closed on any
  verify error: delete the staged file, return error.
- Unit tests for: signature too short, wrong length, wrong signer,
  valid signature.

### B. Updater `download` endpoint
- Mirror the marketplace pattern: HTTPS + sha256 verify to a staging
  dir, cap, const-time compare.
- Do NOT attempt the installer handoff yet (dmg open, msi install,
  AppImage chmod+run) — that's platform-specific and error-prone.
  Return the staged path and let the caller decide; a follow-up
  commit adds the handoff per OS.
- Reuse `crate::marketplace::download_and_verify` by generalizing it
  (same URL/sha256/size rules) rather than copying.

### C. Host integration tests for updater/marketplace
- Add an in-process `hyper` or `axum` test server to the Rust tests
  (dev-dep). Serve a known payload, verify a happy-path
  download+hash. Cover: 404 for updater, size-cap enforcement,
  mid-stream disconnect cleanup.
- These are the first real network tests in the eyepiece-pc crate —
  tread carefully with port allocation (bind 0, read the port).

### D. `core.display::compose_overlay` design doc (prose only)
- `docs/compose-overlay.md`: lay out the three options for how
  `camera_pip` gets a PiP onto the GUI plane — plane injection via
  `duss_hal_display_push_frame`, GUI-buffer blit from `core.display`'s
  SHM worker, DJI pipeline reroute (asking Real View to render into a
  second surface). Pros/cons of each, which is testable without
  hardware, which needs probe output first.
- Doc only; no API surface change. The actual API lands when
  `camera_probe` output identifies the Real View pipeline.

### E. `font_engine` LD_PRELOAD interposer scaffold
- New file `mods/font_engine/interposer/interposer.c`, built as a
  separate `.so` under the mod's build.bins. For now just exports a
  placeholder function with the signature we expect the atlas lookup
  to have (TBD by `font_probe`). Guard with a feature flag
  `"interposer": false` in config so it's off by default.
- The scaffold writes a log line with the mapped atlas pointer from
  `fe_current_atlas()` whenever it's called. Pure instrumentation
  until the real function is identified.

### F. `tgd commit/finalize` for marketplace (harder)
- Check whether `host/eyepiece-pc/crates/eyepiece-pc/src/goggles.rs`
  already has a ControlLink Cmd channel that can carry a
  "commit-staged-bundle" message. If not, this is a bigger surface
  change — split into its own PR and leave a TODO.

### G. Polish and consolidation
- Add `--help` to every probe binary.
- Strip any warnings from `./tg dev build --experimental` (there is a
  size budget warning that's expected; others should be fixed).
- Top-level README: one-paragraph section about the three probes and
  how to run them, linking `docs/next-session.md`.

## Hardware-blocked items (left for the user's own probe run)

Do NOT try to work around these; wait for the user to run the probes
themselves per `docs/next-session.md`:

- `camera_pip` frame interposition (needs the Real View sensor id)
- `font_engine` real LD_PRELOAD hook (needs the atlas-lookup function)
- `mobile_bitrate` DUML opcode send (needs the opcode from a sniffed
  slider move)

## Cadence

1. `git log tinkerglass-fork/tinkerglass/main-review --oneline -5` to
   see the current head. If someone already landed past `09916c3`,
   sync and re-plan from the new state.
2. Pick 2–4 items from A–G above.
3. For each: branch nothing (work on `tinkerglass/main-review`
   directly, as the 2026-12-02 block did), one commit per item, DoD
   green between commits, push between commits (not batched).
4. Delegate heavy Rust items (A, B, C) to forks to stay inside the
   5-hour window. The hardware rule binds forks too — repeat it in
   every brief.
5. Stop at 85–90% of the 5-hour window. If work remains and the
   session is still responsive, append a new section to this file
   with what's left for the following window and commit it.
