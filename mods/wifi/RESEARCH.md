# wifi — what v0.1 is and what v0.2 needs

**Status:** v0.1 is a scaffold. It reads SSID/PSK/country from the config
and logs what it would do. The actual driver load + wpa_supplicant startup
isn't wired yet because it needs SELinux-policy work and a root-capable
shell launcher.

## What we found on the Goggles 3

The goggles ship with everything needed for a client-mode WiFi bring-up,
just not enabled on stock boot.

**Chipset:** Unisoc UWE5622 (WiFi + BT combo over SDIO, slot `mmc1:8800:1`).
Already visible as an SDIO device at boot.

**Kernel modules available** in `/system/lib/modules/`:

- `uwe5622_bsp_sdio.ko` — board-support/physical layer (loaded by stock init).
- `sprdwl_ng.ko` — Unisoc SPRD WiFi netdev driver (**NOT loaded** on stock
  boot; loading it creates `wlan0`).
- `sprdbt_tty.ko` — Bluetooth sibling of the same chipset.

**Userspace binaries** in `/system/bin/`:

- `wpa_supplicant`, `wpa_cli` — standard supplicant.
- `hostapd`, `hostapd_cli` — AP mode (not what we want).
- `iw` — wireless tool.
- `start_wifi_hostapd.sh` — DJI's **production** AP bring-up script
  (not a test script; safe to reference for its recipe, but it starts AP
  mode which we don't want).

**Board config** at `/vendor/connectivity/wifi/wifi_board_config.ini`.

**Already loaded on stock boot** (per `lsmod`): `cfg80211`,
`uwe5622_bsp_sdio`, `dji_wl` (16 KB — likely a thin DJI wrapper).

## The bring-up recipe (adapted from start_wifi_hostapd.sh for client mode)

```sh
# 1. Copy the board config into the writable mirror (required by the driver).
mkdir -p /data/misc/wifi
cp /vendor/connectivity/wifi/wifi_board_config.ini /data/misc/wifi/

# 2. Make sure the BSP layer is loaded (usually already is on stock boot).
grep -q uwe5622_bsp_sdio /proc/modules || \
    insmod /system/lib/modules/uwe5622_bsp_sdio.ko

# 3. Load the netdev driver — this is the step that creates wlan0.
grep -q sprdwl_ng /proc/modules || \
    insmod /system/lib/modules/sprdwl_ng.ko

# 4. Bring the interface up (don't assign a static IP — udhcpc does that).
ifconfig wlan0 up

# 5. Write a minimal wpa_supplicant config from the user's config.
cat > /data/misc/wifi/wpa_supplicant.conf <<EOF
ctrl_interface=/data/misc/wifi/sockets
ap_scan=1
country=<country_code>
network={
    ssid="<ssid>"
    # for WPA2:
    psk="<passphrase>"
    key_mgmt=WPA-PSK
    # for open:
    # key_mgmt=NONE
    # for hidden networks:
    # scan_ssid=1
}
EOF

# 6. Start wpa_supplicant (-B = background).
wpa_supplicant -B -i wlan0 -c /data/misc/wifi/wpa_supplicant.conf

# 7. DHCP.
busybox udhcpc -i wlan0

# 8. Status.
wpa_cli status   # should report state=COMPLETED and an ip_address line
```

## What v0.2 needs

1. **SELinux policy.** From the `dji_glasses` domain (which mods live in),
   insmod is denied, wpa_supplicant likely can't bind its control socket,
   and /data/misc/wifi is probably not writable. Options in order of
   cleanness:
   - A dedicated helper binary in a new SELinux domain that owns the WiFi
     lifecycle; the mod talks to it over a Unix socket. Policy additions
     go in [device/runtime/tgd/selinux/](../../device/runtime/tgd/selinux/).
   - Run the bring-up under `--permissive` as a diagnostic path first
     (per AGENTS.md this is legal with `./tg dev shell --permissive`), to
     confirm the recipe works before touching policy.
2. **Hand-off from the control link.** The host-side form at
   `host/eyepiece-pc/web/src/routes/settings/wifi/+page.svelte` already
   posts to `/api/wifi/configure`; the backend stub in
   `host/eyepiece-pc/crates/eyepiece-pc/src/rpc/web.rs` returns 501 today.
   Needs a new DUML message (`WIFI_CONFIG` with SSID / PSK / country /
   hidden) and a handler in this mod that validates + writes the supplicant
   config + runs the bring-up.
3. **Status polling.** `/api/wifi/status` returns `DISABLED` today; wire
   it to parse `wpa_cli status` output and surface `scan_results`.
4. **Lifecycle on reboot.** Add a `boot.rc`-equivalent hook in tgd so the
   bring-up runs at boot if `wifi.enabled=1` and a country code is set.
5. **Country code before RF.** Enforce in C: never call insmod if country
   is `XX`. The stock DJI FCC/CE tunings are compiled into the driver, so
   `country=` in wpa_supplicant.conf is what sets the regulatory domain.

## AGENTS.md map

- **Rule 1** (no `/system` writes): we only read `/system/lib/modules/*`
  and `/system/bin/*`. All state goes into `/data/misc/wifi/` (the stock
  WiFi script's own writable area) and `/data/vendor/tinkerglass/config/`.
- **Rule 2** (no DJI self-test scripts): `start_wifi_hostapd.sh` is a
  production script, not a test; it does not match the `test_*.sh`
  pattern. It's safe to **read** for recipe. We do not **run** it (it
  configures AP mode, not what we want, and it sets CPU governors).
  `test_wifi.sh`, `test_wifi_bt_link.sh`, `test_wifi_share_switch.sh`
  remain **off-limits**.
- **Rule 4** (nothing from a firmware dump): the `.ko` files and
  `wifi_board_config.ini` stay on the goggles; this mod copies/references
  them at runtime but **does not** carry them in the repo.

## Factory MAC

The factory MAC lives at `/cali/wireless/wifi_factory/softmac.bin`. The
`sprdwl_ng` driver reads it on load (via `wifi_board_config.ini`), so no
work is needed on our side — but note AGENTS.md rule 4: never put a real
MAC in this repo.
