# WiFi configurator — design

Status: host form + control-link schema specced; goggle-side agent not built.
Driver bring-up is multi-day (see §Recon below).

Goal: let the user type SSID + passphrase in the host app and have the
goggles join that network on next boot, so the marketplace (see
[marketplace.md](marketplace.md)) and app updater can fetch from the
internet without being tethered to a PC.

## Host side (tonight-sized)

- `host/eyepiece-pc/web/src/routes/settings/wifi.svelte` — SSID / passphrase
  / "hidden network" / country code (required; no sensible default).
- `host/eyepiece-pc/crates/eyepiece-pc/src/wifi/configurator.rs` — validates
  input and sends a `WIFI_CONFIG` message over the control link.
- Control-link message:

  ```proto
  message WifiConfig {
    string ssid = 1;             // UTF-8, up to 32 bytes
    bytes psk = 2;               // 8..63 bytes for WPA2; 0 bytes for open
    bool hidden = 3;
    string country_code = 4;     // ISO 3166-1 alpha-2, required
  }

  message WifiStatus {
    enum State { UNKNOWN=0; DISABLED=1; SCANNING=2; ASSOCIATING=3;
                 ASSOCIATED=4; GOT_IP=5; FAILED=6; }
    State state = 1;
    string ssid = 2;
    string ip = 3;
    string error = 4;
  }
  ```

The host never persists the PSK in plaintext on disk; it stays in the
Keychain (macOS) / Credential Manager (Windows) / Secret Service (Linux)
and is sent to the goggles only over the USB control link.

## Goggle side (multi-day)

The goggle agent must:

1. **Load the WiFi driver.** The kernel module is not named yet — it must
   be discovered at runtime by scanning `/system/lib/modules` and picking
   the one whose `modinfo` names the WiFi chipset referenced in the
   firmware's board config. Never hardcode a filename from a specific
   firmware version.
2. **Write `wifi.conf`** to `/data/vendor/tinkerglass/config/wifi.conf`
   ([contract/device.json](../contract/device.json):15), a line-based file
   `tgd` can round-trip (AGENTS.md: *Device-side formats … line-based only*).
3. **Start `wpa_supplicant`** using the stock binary at
   `/system/bin/wpa_supplicant` with a config translated from `wifi.conf`.
4. **Run `udhcpc`** on `wlan0` once `wpa_cli status` returns `COMPLETED`.
5. **Expose `WifiStatus`** over the control link so the host UI can show
   progress.

The agent lives in a new mod (`mods/wifi`) and is launched by `tgd` on
boot when `/data/vendor/tinkerglass/config/wifi.conf` exists.

## Recon on the goggles

Observations from a plugged-in Goggles 3 running stock firmware:

- `wlan0` does not exist at boot; no WiFi driver is loaded by stock init.
- `wpa_supplicant` is present at `/system/bin/wpa_supplicant` but no socket
  is created, so `wpa_cli` and `dji_wifi_cli` both fail.
- The factory MAC lives at `/cali/wireless/wifi_factory/softmac.bin` — read
  it into `wpa_supplicant` config, do not copy it into the repo (AGENTS.md
  rule 4).
- DJI ships `test_wifi.sh`, `test_wifi_bt_link.sh`, `test_wifi_share_switch.sh`
  in `/system/bin`. These are self-test scripts and fit AGENTS.md's rule 2
  pattern (they write PWM/OMC/sensor-register-adjacent state). **Never run
  them.** Drive `wpa_supplicant` / `wpa_cli` directly instead.

## AGENTS.md mapping

- Rule 1 (no `/system` writes) — reads from `/system/bin/wpa_supplicant`
  and `/system/lib/modules`, writes only to `/data/vendor/tinkerglass/config/wifi.conf`
  and runtime state under `/data`.
- Rule 2 (never run DJI self-test scripts) — `test_wifi.sh` and its
  siblings are forbidden.
- Rule 4 (no DJI data in the repo) — factory MAC and chipset-specific
  module filenames stay on-device; the repo codes against discovery.

## Regulatory note

Enabling an RF transmitter without a country code is a real compliance
concern. The host UI makes `country_code` a required field (not a default)
and shows a one-time warning that the user is responsible for choosing a
code that matches where the goggles physically are. No regulatory domain
is persisted across country-code changes.
