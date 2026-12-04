# App redesign — spec

Status: design, not yet implemented. Design generated 2026-12-02 by a delegated
Nemotron 3.5 review; cross-checked against this repo's constraints before
landing. Each section cites the AGENTS.md rules it must honour and names the
exact files to add or change, so the work is picked up one section at a time.

## Scope

The current host app (`host/eyepiece-pc`) is Rust + SvelteKit on 127.0.0.1:4174.
It streams Receive video, launches Screen Cast on the goggles over the Rust
ControlLink, and has no marketplace, no updater, no WiFi UI, and no first-time
install flow. This document specs the rewrite — not with code, with contracts
every section can be implemented independently against.

The seven sections below each follow the same template: **design**, **AGENTS.md
constraints each change honours**, **files/paths that change**, and a blunt
**tonight-sized vs multi-day** judgement for scoping.

## 1. First-time install UX

**Design.** A single host-side wizard state machine owns the out-of-box
experience. States: `Disconnected` → `USBDetected` → `USBModePending` →
`ModsPending` → `WiFiOptional` → `Ready`. The app polls USB for VID `11427` /
PID `32` ([contract/device.json](../contract/device.json):144-145). If no
goggles are present, the UI shows a "Waiting for device" panel plus a
read-only marketplace browser so the user isn't staring at a blank screen.
Once detected, the app checks the active USB config; if it is DJI stock
(`rndis,mass_storage,bulk,acm`, `device.json:147`), it guides the user
through enabling tinkerglass USB mode. The wizard then offers mod
installation (local push or marketplace), then an optional WiFi configurator
(§7). Completion writes `onboarding_complete` in the app settings dir.

**AGENTS.md.** Rule 1 (no `/system` writes — USB mode is selected by the
goggles' own `boot.rc` / `tg-usbd`). Rule 2 (installs during onboarding go
through `tgd` commit/finalize if persistent, or RAM push if ephemeral; host
never writes `/vendor`). Rule 4 (no DJI serials/keys in onboarding assets).

**Files.** `host/eyepiece-pc/crates/eyepiece-pc/src/install.rs` (state
machine + USB poller); `host/eyepiece-pc/web/src/routes/install/*.svelte`
(Welcome, PlugIn, EnableUSBMode, InstallMods, WiFiOptional, Complete);
settings file at `~/Library/Application Support/eyepiece/onboarding.json`.

**Scope.** USB detection + waiting panel + state transitions is tonight-sized.
Polished reboot detection and offline marketplace browsing are multi-day.

## 2. Mod settings UI

**Design.** Each mod's `mod.json` carries a settings schema (see
[mods/template/mod.json](../mods/template/mod.json)). The host enumerates
installed mods via the control link, reads each `mod.json`, and renders a
dynamic form. On change, the host sends `SETTINGS_UPDATE` over the control
link (`ff/54/01` or `ff/54/02`, `device.json:157-161`) to a goggle-side
settings agent, which writes `/data/vendor/tinkerglass/config/<mod-id>.conf`
(`device.json:15-16`). The goggle mod loader reads this file on launch; host
caches a local mirror for offline edits.

**AGENTS.md.** Rule 1 (writes to `/data`, never `/system`). Rule 2 (never
touches `/vendor`; `/data/vendor/tinkerglass/config/` is the persistence
layer; `tgd` not involved). Rule 4 (no DJI keys in schemas).

**Files.** `host/eyepiece-pc/crates/eyepiece-pc/src/mods/settings.rs` (schema
→ form mapper + control-link transport); `host/eyepiece-pc/crates/eyepiece-pc/src/rpc/mods.rs`
(list installed mods, fetch `mod.json`); `host/eyepiece-pc/web/src/routes/mods/[id]/settings.svelte`
(dynamic form); goggle-side mod loader reads `/data/vendor/tinkerglass/config/<id>.conf`
(line-based per AGENTS.md note: `tgd` parses no JSON).

**Scope.** Flat key/value form + one `SETTINGS_UPDATE` message is
tonight-sized. Nested schemas, validation, and offline caching are multi-day.

## 3. Receive and Send video

**Design.** A unified Video surface replaces the separate Receive panel.
Two modes: **Receive** (goggles → PC over `ff/ff/03`, `device.json:161`) and
**Send** (PC → goggles via `pcdisplay`). A top toggle switches the pipeline.
Both share codec/quality controls: bitrate slider, resolution preset, scale
factor from `screencap_scales: [1, 2, 4]` (`device.json:122`). For Send, the
app calls `/api/launch-mod` to launch `pcdisplay`, then opens the video
pipe. A shared state machine (`Idle → Negotiating → Streaming → Stopped`)
governs both directions.

**AGENTS.md.** Rule 1 (no `/system` writes — uses existing bulk endpoints
and user-space mods). Rule 4 (codecs are standard; nothing extracted from a
DJI firmware dump).

**Files.** `host/eyepiece-pc/crates/eyepiece-capture/` (existing receive
path, reused); `host/eyepiece-pc/crates/eyepiece-av/` (codec/quality
abstraction shared by both directions); `host/eyepiece-pc/crates/eyepiece-pc/src/video/mod.rs`
(unified state machine); `host/eyepiece-pc/web/src/routes/video.svelte`
(unified UI).

**Scope.** Receive-only unified surface using existing frames is
tonight-sized. Send mode with `pcdisplay` launch and adaptive quality is
multi-day.

## 4. Easily-updatable app

**Design.** Desktop app auto-updates via a JSON manifest on GitHub Releases
(primary) with an optional self-hosted fallback URL. On startup (and on
"Check for updates"), the app fetches
`https://api.github.com/repos/<org>/eyepiece-pc/releases/latest` or a custom
URL. Manifest schema: `{ version, channel, notes, published_at, assets: [{
name, url, sha256, size }], signature, min_version, rollout_percent, revoked[] }`.
Verify an `ed25519` signature over the manifest using a public key baked
into the binary at build time. Download `.dmg`/installer, verify SHA-256,
offer install. `revoked[]` is a kill-switch for bad builds.

**AGENTS.md.** Rule 4 (signing key is host-side; nothing from DJI firmware).

**Files.** `host/eyepiece-pc/crates/eyepiece-pc/src/updater/manifest.rs`;
`host/eyepiece-pc/crates/eyepiece-pc/src/updater/sched.rs`; settings file at
`~/Library/Application Support/eyepiece/updater.json`;
`host/eyepiece-pc/web/src/routes/settings/update.svelte`;
`.github/workflows/release.yml`.

**Scope.** Manual "Check for updates" with SHA-256 verify is tonight-sized.
Signed staged rollout with revoked kill-switch and auto-download is
multi-day.

## 5. Marketplace (host side)

**Design.** Configurable GitHub repository. Recommended layout: root
`catalog.json` + bundles attached to GitHub Releases (release attachments
avoid git bloat). Catalog schema: see
[docs/marketplace.md](marketplace.md). Firmware compatibility filters by
`ro.dji.build.version` / `ro.build.display.id` (`device.json:96-99`). Repo
URL lives in `~/Library/Application Support/eyepiece/marketplace.json`,
default is the official tinkerglass org repo.

Install flow: Install clicked → host downloads bundle → verifies SHA-256 +
ed25519 signature → stages to goggle `/data/vendor/tinkerglass/stage/` via
control-link file transfer → either (a) RAM install via `launch_entry` or
(b) full install through `tgd` commit/finalize. The host never writes
`/vendor` directly.

**AGENTS.md.** Rule 2 (only `tgd` writes `/vendor`; host-side staging lives
in `/data/vendor/tinkerglass/stage/`, `device.json:20`). Rule 4 (signatures
are generated by the repo maintainer, never from DJI firmware).

**Files.** `host/eyepiece-pc/crates/eyepiece-pc/src/marketplace/{catalog,verifier,downloader}.rs`;
`host/eyepiece-pc/crates/eyepiece-pc/src/rpc/marketplace.rs`;
`host/eyepiece-pc/web/src/routes/marketplace/+page.svelte`;
`~/Library/Application Support/eyepiece/marketplace.json`.

**Scope.** Fetch default catalog, list mods, download + verify is
tonight-sized. Configurable repo URL + `tgd` commit/finalize + firmware-compat
filtering is multi-day.

## 6. Marketplace (goggles side)

**Design.** A goggles-side Screen mirrors the host catalog. The usable
eye-UI is ~800×600 of the 1920×1080 panel (`device.json:163-166`); layout is
a single-column vertical list of mod cards, D-pad navigable using
`device.json:133-140` (joystick axes are mirrored per AGENTS.md: pushing up
sends `KEY_DOWN`). If WiFi is up (§7), the goggle app pulls `catalog.json`
and bundles directly over HTTP; if not, it proxies through the paired PC
over the control link. Install path: stage to `/data/vendor/tinkerglass/stage/`,
then invoke `tgd` commit/finalize.

**AGENTS.md.** Rule 2 (`tgd` owns `/vendor` commit/finalize). Rule 1 (no
`/system` writes). Rule 4 (no DJI keys in goggle UI).

**Files.** New mod: `mods/marketplace/` with `mod.json`, bridge binary that
owns the catalog client + proxy client, and a UI through `core.display`.
Host: `host/eyepiece-pc/crates/eyepiece-pc/src/rpc/marketplace_proxy.rs`.

**Scope.** Proxy endpoint + goggle stub list with hardcoded catalog is
tonight-sized. Direct WiFi fetch, proxy fallback, `tgd` integration, D-pad
navigation is multi-day.

## 7. WiFi configurator

**Design.** Host app shows a form (SSID, password, optional hidden
toggle). On submit, sends SSID/PSK over the control link to a goggle-side
WiFi agent. The agent must bring up `wlan0`: recon shows no `wlan0` exists,
`wpa_supplicant` is present but not running, and `dji_wifi_cli` fails
because the supplicant socket is missing. The agent must (a) load the WiFi
driver (`modprobe` or `insmod` for the appropriate `.ko` — module name
discovered from `/system/lib/modules` at runtime, never hardcoded), (b)
start `wpa_supplicant` with a config written to
`/data/vendor/tinkerglass/config/wifi.conf`, (c) run `udhcpc`, (d) expose
status back over the control link. Connectivity test: `ping 1.1.1.1` plus
`wpa_cli status` returning `COMPLETED`. Regulatory judgement: enabling RF
without a country code is a real compliance concern; show a one-time warning
and do not persist a regulatory domain.

**AGENTS.md.** Rule 1 (reads from `/system/bin/dji_wifi_cli` but writes only
to `/data/vendor/tinkerglass/config/wifi.conf`, `device.json:15`). Rule 2
(no `/vendor` writes; `tgd` not involved). Rule 2 bullet in AGENTS.md
("Never run DJI's self-test scripts") — do not run `test_wifi.sh`,
`test_wifi_bt_link.sh`, `test_wifi_share_switch.sh`; use
`wpa_supplicant`/`wpa_cli` directly. Rule 4 (factory MAC from
`/cali/wireless/wifi_factory/softmac.bin` stays on the device, never in the
repo or app).

**Files.** `host/eyepiece-pc/crates/eyepiece-pc/src/wifi/configurator.rs`;
`host/eyepiece-pc/crates/eyepiece-pc/src/rpc/wifi.rs`;
`host/eyepiece-pc/web/src/routes/settings/wifi.svelte`;
`/data/vendor/tinkerglass/config/wifi.conf` on goggle; a new mod or extension
to `core.link` that runs the agent.

**Scope.** Host form that sends SSID/PSK and a goggle-side stub that writes
`wifi.conf` is tonight-sized. Driver bring-up, DHCP, connectivity test, and
reboot persistence is multi-day — the kernel-module discovery alone is a
spike.

## Summary

| § | Ship-first slice (tonight) | Multi-day |
|---|---|---|
| 1 | USB poller + wizard shell | Reboot detection, polished panels |
| 2 | Flat form + one SETTINGS_UPDATE | Nested schemas, validation, offline cache |
| 3 | Unified Receive surface | Send mode + adaptive quality |
| 4 | Manual Check-for-updates | Signed rollout, kill-switch |
| 5 | Catalog fetch + verify (see §5) | Configurable repo, `tgd` integration |
| 6 | Proxy + hardcoded goggle list | Direct WiFi fetch, `tgd` commit |
| 7 | Host form + `wifi.conf` write | Driver bring-up, DHCP, reboot persistence |
