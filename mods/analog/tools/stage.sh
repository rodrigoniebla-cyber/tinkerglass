#!/bin/sh
# stage.sh — put OpenDJI's Sparrow2 tools where the Analog FPV screen expects
# them, and optionally load the hook. Run this on the PC, with the goggles
# connected and `./tg adb` (or plain adb) working.
#
#   ./stage.sh stage          push the tools to /data/local/tmp and chmod +x
#   ./stage.sh bringup        stage, then load the volatile AP hook (needs the
#                             pigeon on a za530_* slot: stock UI -> Linking -> O4)
#   ./stage.sh status         show what the goggles see
#
# The bringup is OpenDJI's own s2_ap_bringup.py: it drives adb and the
# Sparrow2 LK UART console, patches one word in the AP's init table and loads
# the hook into ITCM. It is 100% volatile — a power-cycle restores stock.
#
# Nothing here writes /system, flashes, or touches cmpu_pro.
set -eu
cd "$(dirname "$0")/opendji"

ADB="${ADB:-adb}"
say() { printf '%s\n' "$*"; }

stage() {
    say "[*] pushing tools to /data/local/tmp"
    $ADB push die_probe        /data/local/tmp/die_probe
    $ADB push s2_usb3_ctl      /data/local/tmp/s2_usb3_ctl
    $ADB push s2_sdr_daemon    /data/local/tmp/s2_sdr_daemon
    # the G3 (fw-1400) hook, under the name the bringup loads
    $ADB push s2_ap_hook_g3.bin /data/local/tmp/s2_ap_hook.bin
    $ADB shell 'chmod 755 /data/local/tmp/die_probe /data/local/tmp/s2_usb3_ctl /data/local/tmp/s2_sdr_daemon'
    say "[*] staged"
}

status() {
    say "[*] pigeon slot:"
    $ADB shell 'cat /cali/sdr/nvram/pigeon_current_type 2>/dev/null || echo "(unreadable)"'
    say "[*] hook (PING on iface 10):"
    $ADB shell '/data/local/tmp/s2_usb3_ctl ping 2>&1 | head -n1 || echo "(not loaded)"'
    say "[*] daemon:"
    $ADB shell 'pgrep -f "s2_sdr_daemon --daemon" >/dev/null && echo running || echo stopped'
}

case "${1:-}" in
    stage)   stage ;;
    bringup) stage; say "[*] loading the hook (OpenDJI s2_ap_bringup.py)"; python3 -I s2_ap_bringup.py ;;
    status)  status ;;
    *)       say "usage: $0 <stage|bringup|status>"; exit 2 ;;
esac
