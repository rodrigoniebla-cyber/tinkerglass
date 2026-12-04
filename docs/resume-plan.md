# Resume plan for the tinkerglass mods work

This file is read by a scheduled cloud agent at each 5-hour window reset.
If you (human) are reading this and want to pick up by hand, start a
local Claude Code session in this repo and say "resume tinkerglass"; the
memory files have the same plan plus the local-only hardware rule.

## Hard rules (binding on every agent and subagent)

1. **Hardware rule (updated 2026-12-03):** the **main agent** (this session's
   top-level Claude) may run anything the task needs against the plugged-in
   Goggles 3 — `./tg adb`, `./tg dev push`, `./tg dev shell`, `./tg dev key`,
   `./tg start`, `./tg boot`, direct `adb`. Check AGENTS.md's "never" list
   (rule 1 `/system`; rule 2 the DJI self-test scripts) before each command
   and say in one line what the command does and why it's safe before
   running. **Subagents and forks never touch hardware** — enforce this in
   every delegated brief ("host-side only; no `./tg` command that reaches
   the device").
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
| HEAD | updater: real download endpoint, factored marketplace downloader |
| (prev) | eyepiece-pc: ed25519 signature verification in marketplace_install |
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

### A. ed25519 signature verification in `marketplace_install` — **DONE**
Landed. Key is read from `EYEPIECE_RELEASE_PUBKEY` (hex 32 bytes);
unset falls back to sha256-only with a warning. Signature is over the
lowercased sha256 hex string. Fail-closed on key-set+no-sig and on any
verify error; tempfile is deleted on failure before the atomic rename.
15 unit tests (parse, env loader, all four state combinations, wrong
signer, wrong message, bad hex sig).

### B. Updater `download` endpoint — **DONE**
Landed. The download+verify core was factored into `crate::download`
(`VerifiedDownload`, `StagedFile`, `MAX_BYTES`, `fetch_and_verify`)
and shared with marketplace. New `crate::updater::download` adds
filename sanitization (ascii alphanumerics + . - _; leading dots
rejected; path separators stripped; falls back to `update.bin`) on
top of the shared helper and exposes `download_update`. The POST
/api/updater/download handler now parses an `UpdateDownloadRequest`
(url, sha256, expected_size, optional tag) and stages to
`<settings_parent>/updater-staging/`. Platform-specific installer
handoff is still a separate pass.

### C. Host integration tests for updater/marketplace — **DONE**
Landed. An in-process axum test server (axum is already a crate dep, so no
new dev-deps) bound to `127.0.0.1:0` exercises `fetch_and_verify` and
`marketplace::download_and_verify` end-to-end through their real reqwest
+ sha256 + ed25519 paths. A `#[cfg(test)]` seam
(`fetch_and_verify_allowing_http`, `download_and_verify_allowing_http`)
disables the `https_only` gate so tests can hit `http://127.0.0.1:<port>/`
without a self-signed cert. Seven tests: happy path, 404 (tempfile
cleaned up), size-cap trip via `expected_size` (tempfile cleaned up),
mid-stream disconnect (tempfile cleaned up), sha256 mismatch (final
file absent, tempfile deleted), ed25519 happy-path end-to-end for the
marketplace, and ed25519 wrong-signer rejection (staged bundle deleted).
Lives in `src/integration_tests.rs`. `cargo test --lib` on this macOS
fails to link from a pre-existing ScreenCaptureKit SDK mismatch; CI
Linux runs it.

### D. `core.display::compose_overlay` design doc (prose only) — **DONE** (`6827498`)
- `docs/compose-overlay.md`: lay out the three options for how
  `camera_pip` gets a PiP onto the GUI plane — plane injection via
  `duss_hal_display_push_frame`, GUI-buffer blit from `core.display`'s
  SHM worker, DJI pipeline reroute (asking Real View to render into a
  second surface). Pros/cons of each, which is testable without
  hardware, which needs probe output first.
- Doc only; no API surface change. The actual API lands when
  `camera_probe` output identifies the Real View pipeline.

### E. `font_engine` LD_PRELOAD interposer scaffold — **DONE**
Landed. `mods/font_engine/interposer/interposer.c` ships the override
shape as part of the mod's preload .so: a placeholder function
`fe_placeholder_glyph_lookup(face, glyph_id, *out_size)` with
`dlsym(RTLD_NEXT)` fallthrough, an atomic `g_enabled` toggle, and a
read through the existing `fe_current_atlas()`. A new `interposer`
config key (bool, default false) is declared in `mod.json`; activation
is renaming the placeholder symbol to the real DJI function (TBD by
`font_probe`) and wiring the config read in `font_engine.c`'s
`reload()`. Compiles clean with host clang; tg build was not run
locally because this host has no NDK — CI covers it.

### F. `tgd commit/finalize` for marketplace — **DONE**
Landed. End-to-end: protocol gains a new `Install` request / `Installed`
response plus `CAPABILITY_INSTALL`, `CODE_INSTALL_VERIFY`, and
`CODE_INSTALL_BUSY`; both proto copies (authoritative
`contract/tinkerglass-control.proto` and `host/eyepiece-pc/contract/`)
are in sync and `./tg dev proto` regenerated the nanopb code for
`device/core/link`. `eyepiece-link::ControlLink::install(stage_path)`
threads the request with a 120-second timeout and maps error codes to
sentences. `goggles.rs` adds `Cmd::Install { stage_path, reply }` and
`Monitor::install(stage_path) -> Result<String, String>`, with a
`sync::OnceLock<Monitor>` hook plumbed from the worker thread to the
web `App` via `Startup`. `marketplace_install` in `rpc/web.rs` calls
`Monitor::install` through `spawn_blocking` after the ed25519 check,
deletes the staged file on success, and returns `{ok, version,
bytes}`. On the device side `link.c` gains `do_install` which
validates the path (must live inside `TG_PATH_STAGE`, no `..`, must
exist) and forks `/system/bin/tgd commit <path>`, mapping exit 2 to
busy, 127 to IO, anything else to verify; the Welcome now advertises
`CAPABILITY_INSTALL`. TS client (`host/core/src/link.ts`) gains the
`install()` method, the `Installed` type, and the new `CAPABILITY` /
`CODE` entries so the host link test suite can round-trip the new
request.

Deferred follow-ups (no blockers):
- Pushing the staged bundle from the PC to the goggles' stage dir is
  still manual; the existing `writeFile` RPC can do it in chunks, but
  wiring that into `marketplace_install` is a separate concern.
- Monitor::install timeout path has no unit test — the current
  120-second constant makes a fast test awkward; next pass could
  factor the timeout out for test injection. The staged-path safety
  checks in `do_install` are covered by code review but not yet by a
  dedicated tgd host test.

### G. Polish and consolidation — **DONE**
`--help` on the probes and the README section landed in `01f5edc`; `./tg dev build
--experimental` prints only the expected size-budget warning.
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

## 2026-12-03 window (cloud agent): A–G closed, what is next

Queue A–G is done. This window found F's device side broken and fixed it:

| Commit | What |
|---|---|
| `748199b` | core.link `do_install` exec'd `/system/bin/tgd` (does not exist; tgd is `<version>/bin/tgd`), so every Install answered CODE_IO. Now runs the running version's tgd via `run_capture`, checks `stage_path` on its device form, requires a directory, passes tgd_fail's error text on, and BUSY comes from an in-process guard (tgd's exit 2 is a usage error, not a lock). Host test in `device/core/link/test`. Also fixed: the hello test missed `CAPABILITY_INSTALL`, and font_engine's `interposer` label broke `./tg dev build` (over 60 chars). |
| `773ed9e` | `Monitor::install` timeout factored out (`install_within`), three unit tests |

### H. Getting the marketplace bundle onto the goggles — **option 2 shipped, install-on-device is the follow-up**

Owner picked option 2 on 2026-12-03: "Let the browser UI do it with the
existing TS installer over the link (LinkGoggles), eyepiece-pc only
downloading and verifying. No second planner."

Shipped this window:

- `marketplace_install` (eyepiece-pc `rpc/web.rs`) now downloads + verifies
  only. The response is `{ok, bytes, sha256}`; no ControlLink call anymore.
  The `goggles.install` plumbing from F (`Monitor::install`, `Cmd::Install`,
  `ControlLink::install`, device-side `do_install`) stays available for a
  future CLI direct-install tool but is unused on the marketplace path.
- New `GET /api/marketplace/staged/{sha256}` endpoint streams the verified
  bundle to the browser as `application/octet-stream` and deletes the staged
  copy after the read. The path parameter is rejected unless it's 64 hex
  chars, and the handler scans the staging dir for a file whose on-disk
  sha256 matches — so arbitrary paths never reach the filesystem.
- Browser `/marketplace` page now has an **Install** button per mod. On
  click it POSTs the install request, then GETs the staged bundle as an
  `ArrayBuffer`, verifying `bytes` matches end-to-end. Status shows under
  each card.

**Follow-up — install-on-device.** `install()` in `host/core/src/install.ts`
takes a `Device` (shell / push / pull). `LinkGoggles` implements `Goggles`
(write_file / set_config / status) — a different, lower-level surface.
Running `install()` over LinkGoggles needs one of:

- A `LinkGogglesDevice` adapter in `host/core/src/` that implements
  `Device` by composing LinkGoggles primitives. `sh()` is the tricky one:
  either add a plain "exec" RPC to the control link (one more Install-sized
  proto round), or synthesise it by writing a script and launching it. The
  write/push mapping is straightforward (`LinkGoggles.writeFile`).
- OR: refactor `install()` to take a smaller interface that LinkGoggles
  already satisfies. Likely harder — `install()` is shell-heavy.

Once one of those lands, the Install button becomes:
```ts
const bundle = await readBundle(buf, "marketplace");
await install(dev, bundle, { mods, bootStart: false }, { ... });
```
replacing the "install-on-device: pending LinkGoggles adapter" status.

### Other small follow-ups (host-side, can be done unattended)
- `docs/safety.md` now lists "Install over the control link" as host-tested, not validated
  on hardware; open question there is whether `tgd commit` from `core.link`'s domain can
  remount `/vendor` under enforcing (the user's hardware run).

### Environment notes for the cloud container
- The NDK is not preinstalled: `curl -L -o ndk.zip https://dl.google.com/android/repository/android-ndk-r27b-linux.zip`,
  unzip to `~/Android/Sdk/ndk/27.1.12297006`.
- `cargo check -p eyepiece-pc` needs `apt-get install libpipewire-0.3-dev libspa-0.2-dev
  libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev libavfilter-dev
  libavdevice-dev libclang-dev`. With those, `cargo test -p eyepiece-pc --lib` passes on Linux
  (87 tests, including C's integration tests).
- `pnpm test` also runs `host/eyepiece-pc/web`'s vitest: `pnpm install` there first.
- In the cloud checkout the remote is `origin` = rodrigoniebla-cyber/tinkerglass (the fork);
  rule 2's remote names are those of the owner's local checkout.
