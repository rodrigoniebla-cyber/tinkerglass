# Safety

The goggles have no recovery partition and no known way to reflash them. "Bricked" means they no
longer boot. The known ways to get there: writing `/system` (dm-verity with
`restart_on_corruption`), corrupting a boot-critical file on `/vendor` (SELinux policy, init `.rc`,
libraries loaded at boot), raw partition writes, or touching the boot slot or bootloader.
Everything below is designed around avoiding those, and around always getting back to the stock
menu.

## Invariants

| # | Invariant | Enforced by |
|---|---|---|
| I1 | We write only `/vendor/tinkerglass/**` (including the fixed `boot.rc`), `/data/vendor/tinkerglass/**`, and exactly the two boot-trigger files in `/cache/upgrade_test/`. No stock file is changed, so there is nothing to back up or restore. | `tgd commit` writes only below the version dir plus `boot.rc`; index paths are validated; `boot.c` writes only the trigger pair; tests |
| I2 | No code of ours runs in `init`, `dji_sys`, `dji_network`, `adbd`, `dji_upgrade`. | the loader does nothing outside `dji_glasses`; only `tgd` sets `LD_PRELOAD`, only for `dji_glasses`; apps get none; `core.display`'s `read`/`ioctl` interposers are inactive in any process where it was not initialised (`dji_glasses`' children may inherit `LD_PRELOAD`); the boot trigger is one fixed command line that runs in `start_dji_system`'s domain and only calls `setprop` |
| I3 | Every failure of our code ends with the stock `dji_glasses` running. | `tgd` supervisor; tests |
| I4 | Missing or unreadable state means "not armed" / "paused". | `tgd boot`; tests |
| I5 | `/vendor` is read-write only inside `tgd commit`/`finalize`/`rollback`/`uninstall`, and verified read-only afterwards. | `vendor_ro()`; tests |
| I6 | State files are written atomically (tmp, fsync, rename, fsync dir). | `tgc_write_atomic` |
| I7 | Bounded flash writes: ring log of 2 × 256 KiB, rate-limited; no per-frame files. | `tgc_log` |
| I8 | One kernel-memory write per boot, only after every boot gate of `tgd boot` has passed (kill switch, boot mode, firmware build unchanged since install, BACK bypass, attempt ladder): it clears the enforce byte of `selinux_state` through `/dev/mem`, only at a firmware-matrix address whose word has the expected signature. A bypassed or skipped boot writes nothing. A failed switch (no address matches, `/dev/mem` not openable or mappable) starts no session, keeps the stock UI and counts as a failed start, so the attempt ladder pauses boot start after repeated failures (`last_boot`: "skipped: SELinux switch failed"). A host switches a stock-booted unit the same way (busybox `devmem`) once, when its ADB connection opens, independent of those gates (a BACK-bypassed unit is switched when a host connects); a reboot resets it. Where no address matches, the host writes nothing and refuses what needs permissive; the kill switch (`never`, a state file) is still tried (host-tested only). | `tgd` `selinux.c`, called once in `session.c` after the gates; addresses from `contract/firmware.json`; tests |
| I9 | Every directory has the mode and label the contract gives it (`contract/device.json` `tree`), however it was created first. tgd creates and repairs them at commit and at every start, with umask 022; host code creates only the upload stage (with the same mode). Symlinks in the tree are refused, never followed. | `device/runtime/tgd/tree.c`; tests |
| I11 | The USB mode changes the gadget only through init (`boot.rc` actions on `dji.tinkerglass.usb` and `sys.usb.config`), only in a boot session after every boot gate (BACK bypass included), and only once `tg-usbd`'s endpoints exist; if it does not bind, the previous mode comes back. DJI's functions are linked unchanged and never opened (no `ep0` of theirs, no `bulk4` access); our extra `none` action removes our links, so DJI's own modes come back clean. | `tgd` `usb.c`, `boot.rc`, `tg dev build`'s check of `boot.rc` against the contract; validated on hardware |
| I10 | The MCU head-attitude stream is switched only by the hub's IMU helper and stopper, with only the two fixed payloads, and every way the stream ends sends the stop (a forgotten stop writes a router error per packet into `/blackbox`: unbounded flash writes). | `core.hub` (`mcu.h` has no other command; the helper stops on unsubscribe, hub exit and hub death; the hub's stopper after a helper death; the `run/hub/imu_on` marker checked at every hub start and by `tgd` at the end of a session); tests |
| I12 | The O4 radio is changed only in its RAM, only by the `analog` mod's service, and only where the radio's firmware has the expected words. The program added there has no command to transmit. Every way out of analog, a crash of the picture and a killed service included, restarts the radio with DJI's firmware; a power cycle does too. | `mods/analog/view/service.c`, `load.c`, `hook/hook.c`; `mods/analog/test/service.test.ts` |

## Recovery ladder

| Level | Trigger | Needs | Result |
|---|---|---|---|
| 1 | `dji_glasses` crashes | nothing | restarted; 3 crashes in 120 s → stock menu |
| 2 | the start never becomes healthy (35 s) | nothing | stock menu; the log names the suspected module |
| 3 | 2 boots in a row that never ran stably: not healthy, a crash loop, a hang, power-cycling within 35 s, or anything that ends the boot within 2.5 min of a healthy start without an orderly shutdown (a kernel panic, a hard reset); a stop, reboot, power-off or update from a host never counts | nothing | boot start pauses until re-armed |
| 4 | tap BACK repeatedly from power-on until about 25 s in (the stock menu shows from ~10 s, `tgd boot` looks for BACK at ~17–20 s; under enforcing it sees key events, not a held key, since the policy blocks `EVIOCGKEY` and the keys have no autorepeat) | the goggles | stock menu for this boot |
| 5 | the app: Stop, start at power-on off, Uninstall; `tg boot never` (the kill switch: no start at all, also refused from the host, until `tg boot on` or `off`) | PC/phone + USB | stock menu |

**Health** = 35 s after start, the `dji_glasses` that `tgd` started is still running and the loader
reports that every expected module initialised. Frames pushed by the UI are logged but not
required: with the screens off (presence sensor) the UI may not render. A boot session stays counted as a boot attempt until it has run 150 s after the health check (2.5 min, shorter than DJI's 3-minute idle timeout; time asleep counts)
(`boot_stable_s`), the unit shuts down in order (init's SIGTERM) or a host stops, reboots, switches off or updates it: a failure that shows only
minutes later still moves the ladder (a kernel panic once followed a UI kill by about two
minutes, see Known gaps).

**Suspect** = the module whose `tg_mod_init` was running when the process died (breadcrumb), else
the library that contains the crash address (best effort, recorded by the loader's signal
handler).

## Boot start (opt-in)

On fw 01.00.1600 init reads no rc from writable storage: it parses `/init.rc`,
`/init.environ.rc`, `/init.devtmpfs.rc` and `/system/etc/init` only. It does run a caller-controlled command line, though: `product_debug_config` runs
`start_upgrade_test.sh -r` on every boot, `upgrade_test load_cmd` reads
`/cache/upgrade_test/upgrade_info` and `UP_INFO_BLK_UP_TEST_SAVED_CMD`, deletes both and runs the
string as root in `u:r:start_dji_system:s0`. `tgd` plants exactly one fixed command there,
compiled into the binary and never read from a file:

```
/system/bin/setprop ctl.loadrc /vendor/tinkerglass/boot.rc; /system/bin/setprop dji.tinkerglass.boot 1; : upgrade_test
```

`ctl.loadrc` makes init parse `/vendor/tinkerglass/boot.rc` in RAM (synchronously, in the
property-service thread; a runtime-loaded `on property:` action matches later property changes),
and `dji.tinkerglass.boot=1` starts `tinkerglass_boot`. `tgd` is labeled `dji_services_exec`, so init's
existing transition runs it in `u:r:dji_services:s0`. Every failure (missing or mismatched
trigger files, missing rc, mislabeled binary) ends with init doing nothing: the stock UI runs.

`tgd boot` leaves the stock UI alone unless: armed, kill switch off, `bootmode` 0 (a charger boot
is not ours), `/data/dji/amt/state` not an aging mode, firmware build unchanged since the
install, BACK not held, fewer than 2 failed starts, and then the switch to permissive SELinux
succeeds (I8; after a failed one the next boot tries again). Every early exit decides what the
*next* boot finds, because the boot that used the trigger consumed it: retry after a bypass or an early
error; nothing after disarm, the kill switch, a firmware change or the attempt ladder.

The two files are derived state: `/cache` is wiped by the stock clean-log path, by factory/aging
scripts, by `fs_mgr` on a mount failure and possibly by an OTA. `tgd boot` plants them before it
touches the UI (so a crash during the start retries once), a manual `tgd start` repairs a wiped
`/cache` while armed, and `tg boot off`, `tg uninstall` and a commit without a `boot_rc` all remove
them. The kill switch keeps an armed trigger: the next boot still runs it and starts `tgd boot`,
which exits before touching the UI and plants nothing (the stock reader already consumed the
files), so the boot after that is plain stock. That lets the first boot on new hardware prove the
handoff without taking over the stock UI.

`tg boot never` is that kill switch (`tgd safe on`, after stopping a running session); `tg boot
on` and `tg boot off` end it, in an order where no step in between
allows more than the end state: `off` disarms (removing the trigger) before the kill switch goes;
`on` lifts it only right before arming (tgd refuses to arm while it is on) and puts it back if
arming fails. tgd itself is unchanged: `arm`, `disarm` and `safe on|off` are its commands.

The same tag carries DJI's own saved command (upgrade_test's resume after a reboot). When the
stock reader would run a command that is not ours on the next boot (the tag names a size, the
block holds that many bytes with the marker, and it is not our payload), `tgd` neither overwrites
nor removes it: `tgd arm` refuses ("power-cycle once"), a session start skips the plant and logs
it, and that boot belongs to DJI. A missing or damaged pair runs nothing and is simply replaced.

Known gaps: an interrupted charger boot can lose the trigger. Switched off on USB, the unit
boots into charger mode, where the stock reader consumes the trigger at ~5 s and `tgd boot`
plants it again milliseconds later; powering on within that window leaves the next boots stock
until a host session (`tg arm`, `tg start`) plants it again. Safe, but boot start silently
stops. Also: the unit once panicked (`hung_task`, the only panic in more than a hundred recorded
boots) about two minutes after an install had restarted the UI twice within two seconds: DJI
daemons hung in `optee_open_session` from 10 s after a stock `dji_glasses` was SIGKILLed 1.5 s
into its start. Not reproduced, cause not proven. Hence the stable period above, and `tgd` never
stops a `dji_glasses` (stock or ours) that started less than 15 s ago (`ui_settle_s`): it waits,
except on an orderly power-off. In-process mods need the restart: `LD_PRELOAD` is read only at
exec, and the trigger runs ~11 s after the stock UI started. If `tgd` itself dies after stopping
the stock UI, nothing restarts the stock UI for that boot (the counter catches it on later
boots); stop sessions with `tgd stop`, never `setprop ctl.stop tinkerglass` (init kills the whole
process group and the UI stays down until a restart). An rc failure can't loop the unit: the
services are not `critical`, syntax errors are skipped, a missing or mislabeled `tgd` is simply
not started. The one write that could stop a boot is damage to `/vendor` during an rw window
(first-stage init loads the SELinux policy from `/vendor/etc/selinux`), which is why rw windows
stay short and verified.

## Validated vs. not yet validated

Hardware results are on fw 01.00.1600. `contract/firmware.json` also lists 01.00.0900 and
01.00.1500 as untested: the ADB and SELinux values (one set for every firmware) are reported
working there; nothing of tinkerglass is validated on them and boot start is off.

| Item | Status |
|---|---|
| tgd install transaction, boot decisions, supervisor, fallback, RAM installs, directory tree | host tests (`device/runtime/tgd/test`, `host/core/test`) |
| TS planner ↔ C index parser | host test |
| ADB enable over DUML (`tg adb`) | **validated on hardware** |
| SELinux mode detection and the host's permissive switch (busybox `devmem`) | **validated on hardware** (while enforcing, reading the mode is denied: that denial is what "enforcing" looks like) |
| `tgd boot`'s permissive switch (I8) | **validated on hardware** (a normal boot switches before the modded UI; a charger boot and a BACK-bypassed boot write nothing and stay enforcing); host-tested against a fake `/dev/mem` |
| RAM install: tgd mounts the tmpfs, labels on tmpfs files, empty mount point created once | **validated on hardware** |
| Development-site update tried over an existing install | host-tested for RAM target, boot state and no `/vendor` remount; restored install after reboot and web UI **not yet validated** on hardware |
| Sessions: health, stop, restart, crash fallback | **validated on hardware** |
| Real install on `/vendor`: atomic swap, labels, `/vendor` read-only afterwards, natartos removed, `/vendor` otherwise byte-identical to stock | **validated on hardware** |
| Mods and host sessions in `dji_services` | **validated on hardware**, under enforcing (before sessions became permissive) |
| Boot start: `ctl.loadrc` of the runtime rc, its `on property:` action, `tgd boot` in `dji_services` | **validated on hardware** (kill-switch boot; a boot that takes over the UI, 2026-12-06) |
| `tg boot on\|off\|never` (the order of arm, disarm and the kill switch) | host-tested (`host/core/test/install.test.ts`, against the host `tgd`); **not yet validated** on hardware |
| Labels persisting across a reboot, nothing starting by itself | **not yet tested** |
| `tg reboot` / `tg shutdown` from a host session (hub, link and apps stop first; `sys.powerctl reboot`, or SysMode level 6 as the power button) | **validated on hardware** (2026-12-01): back on USB ~20 s after a reboot; switched off like the stock power-off (charger mode on USB), on again with a normal press. A kernel power-off (`sys.powerctl shutdown`) is not used: the power MCU then ignored the button until a 30 s press |
| Reboot / power-off over the control link, the web app's only way (core.link's `power` writes the same `run/power.req` as `tgd power`) | host-tested (`device/core/link/test`); **not yet validated** on hardware |
| Bypass key at boot | **validated on hardware** (BACK taps at power-on: stock menu for that boot; tested by hand, recorded 2026-12-01) |
| ADB enable while the UI is stopped or crash-looping | **not yet tested** (expected to work: the handler runs in `dji_network`) |
| core.display detour, GUI-hide lease, `EVIOCGRAB` block | **validated on hardware** |
| Background suppression while a shown GUI lies over an app's picture (layer opacity only; visibility and key focus untouched) | **validated on hardware**: background gone, OSD shown during the stream, menu and BACK work afterwards; unit host-tested (`device/core/display/test/bgsupp.test.ts`) |
| Key filter in core.display | host-tested (`device/core/display/test`); **not yet validated** on hardware |
| core.menu: entries from manifests, apps started with fork/exec | **validated on hardware** |
| UI toolkit and settings app (self-drawn frames on the video plane, buttons, screenshots, save, reload) | **validated on hardware** |
| Popup mode (the settings card drawn by the UI itself through core.display, live GUI around it, BACK closes it; each frame copies and redraws only what changed) | **validated on hardware** under enforcing; the frame protocol (`tg_popup.h`: changed area, seqlock) host-tested (`device/core/display/test`) |
| Settings applied through `run/reload.req` from the web app | host-tested; **not yet validated** on hardware |
| PC Display: bridge, hardware decode, display output, BACK exit, also under enforcing | **validated on hardware** with eyepiece-pc 0.3 |
| Background mod: uploaded picture | **validated on hardware** |
| Background presets (shipped JPEGs served by the mod), live refresh | host-tested (`mods/background/test`); **not yet validated** on hardware |
| OSD fonts (`osd_fonts`): own atlases for the Betaflight/INAV overlay (`font`, `icons`) | **validated on hardware** with an aircraft sending a Betaflight OSD: text and symbol layers composed on the goggles, the live switch between them and back to DJI's; the INAV canvas **not yet validated**; composition and damaged packs host-tested (`mods/osd_fonts/test`) |
| OSD fonts (`osd_fonts`): glyphs of the goggles' four OSD text faces from an atlas (`goggles_font`) | bundled atlases **validated on hardware** as a separate library (DJI's spacing kept, icons and other fonts untouched, `dji` serves nothing); atlas checks host-tested (`mods/osd_fonts/test`); upload from the app and both parts active in one UI **not yet validated** on hardware |
| Sounds mod (sets, live setting with preview, volume slider) | **validated on hardware**; loudness per volume step not yet judged by ear |
| Analog (`analog`): loading the radio on the goggles, picture (NTSC, colour), search, channel change, leaving to O4 and back, recording, the Album, the no-signal message | **validated on hardware** on the bench (2026-12-08, one transmitter on R6): an O4 Pro air unit linked after analog. Since then the files moved to the data tree: there only the start and the picture are validated |
| Analog: the best of the four antennas, the slow DC correction | **validated on hardware** on the bench (2026-12-08): 120 starts and channel changes, 24 changes of gain and 60 s of picture without a lost sample, 1043 changes of antenna; after the changes for a running O4 aircraft again 60 starts, 24 changes of gain and 60 s; host-tested (`mods/analog/test/antenna.test.ts`) |
| Analog: in flight | one short flight close to the pilot (2026-12-08, one battery): good picture |
| Analog: from O4 to analog while the O4 aircraft stays on | **validated on hardware** (2026-12-08): 12 of 12 radio starts did not link with the aircraft; 5 of 5 switches from a running O4 picture needed one radio start, about 5 s; also by hand from the menu |
| Analog: no screensaver; the UI starting with analog on and no O4 aircraft; the radio staying off O4's channels while the picture is paused | **validated on hardware** (2026-12-08, over USB): a forced screensaver closed 3 of 3 times, 5 of 5 starts, 6 of 6 pauses; 24 analog sessions in a row; 3 of 3 session stops left the stock radio and its service running. With an O4 Pro on, switching there and back and the channel list by hand. Not repeated without the cable |
| Analog: refusing to leave O4 while its aircraft is armed | **validated on hardware** (2026-12-08, O4 Pro armed on the ground): ANALOG refused while armed, accepted once disarmed; the service's own refusal with a simulated aircraft. Not yet tested in flight, or with another aircraft |
| Analog: at range, next to other transmitters, PAL, the latency from camera to eye | **not yet tested** |
| Analog: service (crashes, hangs, a stop at any moment, a killed service), channel list, Select Aircraft row, decoder's masking of bursts | host-tested (`mods/analog/test`) |
| Screenshots (`tg dev snap`) and buttons (`tg dev key`) | **validated on hardware** |
| Video-interface lock shared by PC Display and Screen Cast | host-tested (`device/lib/usbvideo/test`); **not yet validated** on hardware |
| Screen Cast, liveview source (`--source=liveview`): the bridge subscribes to DJI's media data channel `zv900_app_liveview_chn` through DJI's client libraries (dlopen from `/system/lib64`, read only) and forwards the H.264 access units | **validated on hardware** (RAM push, SELinux enforcing, no denials from the bridge): a 20 s run gave 947 frames at 44.7 fps and 3.3 to 3.8 Mbit/s, `ffprobe` reads High profile, level 5.2, 1920x1080, a decoded frame matches `tg dev snap`; the bridge uses about 13 MB and no measurable CPU. The browser panel's WebCodecs player was run in Chrome on Linux against an installed build and showed the live stream; with a drone (O3 Air Unit) linked it showed live video at 49.9 fps and 20.0 Mbit/s. The structure layouts of DJI's client calls were found on this firmware (01.00.1600) only; other firmware may change them. **Not validated**: a long run, and the second PC-side consumer of the same channel while DJI's own phone-app share is on |
| Screen Cast, drone source (`--source=drone`): the bridge subscribes to the media data channel `zv900_liveview_pigeon_chn` (the camera picture before the OSD is drawn) through DJI's client libraries and forwards the decoded NV12 frames raw | **validated on hardware** (RAM push, SELinux enforcing, no bridge denials, O3 Air Unit linked): 1440x1080 NV12 frames (stride 1536), a decoded frame shows the camera picture with no OSD or menus (O3 Air Unit, and an O4 Air Unit); the source delivers about 50 fps; USB 2.0 (480M) carried 1440x1080 at 9 to 10 fps (168 to 187 Mbit/s, about 150 ms callback to write) and 720x540 at 27 to 29 fps (125 Mbit/s, about 30 ms). CPU use of the bridge was not measured. `liveview_wlvdec_chn` gave no frame with the drone linked. **Not validated**: the browser panel's NV12 view; the second channel's behaviour with the drone off; no hardware encoder path was tried, so raw frames are all it carries |
| Network mod (`mods/network`), hotspot (`mode=ap`): hostapd as `wifi`, dnsmasq, the holder process, the state file | **validated on hardware** (RAM push, SELinux enforcing, no denials from the session): `tg network` saved and read back the settings and refused a short password, channel 14, an unknown mode, a quote in the name and an unknown flag before the goggles were contacted; `tg config network` hid the password. More → Network brought the hotspot up (WPA2, channel 11, 802.11n); a phone joined it, got 192.168.4.53 from dnsmasq with no default route and pinged 192.168.4.1. More → Network again took it down: no hostapd, dnsmasq or holder left, no state file, `wlan0` down |
| Network mod, join (`mode=join`): wpa_supplicant as `wifi`, busybox udhcpc with the program itself as its script | **validated on hardware** on a WPA2 home network: More → Network had an address by DHCP in about 8 s, no default route added, ping both ways; `network status --json` up; `network up ap` while joined refused (exit 1), a plain `network up` changed nothing (`changed=0`); `network down` left no wpa_supplicant, udhcpc or holder and `wlan0` down; a second `down` said already down; `up` with the mode off exited 3 and touched nothing. Earlier runs of the same `wifi*.c` code: a wrong password ended the bring-up after 20 s with nothing left running; the menu entry chosen again during bring-up and SIGTERM during association and during DHCP left no daemon and `wlan0` down; `dji_network` kept its pid and start time |
| Network mod: refusing while DJI's own Wi-Fi runs (a hostapd or wpa_supplicant not ours); the CLI contract (`up`, `down`, `status`, `toggle`, holder, state file) | host-tested (`mods/network/test/network.test.ts`); DJI's Wi-Fi was not turned on during the hardware runs. The network panel was checked only by `svelte-check`; in a browser against real goggles it is **not yet tested**. The `usb-ethernet` link is not implemented |
| Network mod, limits seen on hardware | `udhcpc -q` takes one lease and does not renew it, so a long session on a short lease can lose its address (**not tested**: renewal was not exercised). Under SELinux enforcing (before #59), `network status` run from the ADB shell (`su`) read the state as down because it could not see the holder. Hotspot (`mode=ap`) was also joined from a Pixel 6 Pro (WPA2, channel 11), which got an address and pinged the goggles |
| Screen Cast over the network mod's hotspot (`mode=ap`): `network up` from the bridge | **validated on hardware** (RAM push, SELinux enforcing): More → Screen Cast brought the hotspot up through `network up` in 0.36 s (`changed=1`, `network.state` up, bridge listening on TCP 47800 and UDP 47801) and a Linux PC saw it beaconing (channel 6, WPA2). The first run was cut short (the PC under test crashed, cause not established); the second run is the next row. |
| Screen Cast over the network mod, second hardware run (RAM push of the PR branch, SELinux enforcing, no denials from the session; goggles' own Wi-Fi off) | **validated on hardware**: on a joined WPA2 5 GHz network, Screen Cast by `--host` and by `--discover` (1.1 s, address scan): liveview 1920x1080 H.264 at 44.7 fps, 2.5 to 4.7 Mbit/s, 0 dropped, a decoded frame is the DJI idle screen; the menu entry again stopped only the bridge when the link was already up (`changed=0`), and More → Network then took the link down. Screen Cast with the link down brought it up and the second press took it down again. Not tested: streaming over the hotspot (no app on the phone speaks the protocol) |
| Before the split: Screen Cast's own Wi-Fi hotspot, the same code as `mods/network/src/wifi*.c` | **validated on hardware** (RAM push, SELinux enforcing, no denials outside the ADB shell; Linux PC): up in under 0.5 s once the driver is loaded, the PC got 192.168.4.80 and no default route; `tg screencast --discover` (broadcast) and `--host=192.168.4.1` streamed: without a drone 30 fps, 2.4 Mbit/s, 618 and 637 frames in 20 s; with an O3 Air Unit linked the liveview at 50 fps, 20 Mbit/s and the drone source at `--scale=4` (360x270 NV12) at 30 fps, 35 Mbit/s, 0 dropped; the recordings decode with ffmpeg. Stop (the menu entry again) left no hostapd, dnsmasq or bridge and `wlan0` down with no address |
| Before the split: Screen Cast over a joined network (the same code as `mods/network/src/wifi*.c`) | **validated on hardware** on a WPA2 home network (TP-Link Deco, 5 GHz): `--discover` and `--host=` streamed (20 s: 601 and 635 frames, both decode). Discovery: the goggles' sprdwl chip misses broadcasts while asleep (the bridge received no frame at all for over a minute; `iw ... power_save off` changed nothing), so `tg screencast --discover` falls back to asking each address of the PC's /22: found the goggles in about 1.1 s, 3 of 3 times |
| Before the split: stopping Screen Cast during the Wi-Fi bring-up | **validated on hardware**: the menu entry chosen again 0.2 s and 1 s after the start stopped the bridge while Wi-Fi came up; SIGTERM during association and during DHCP ended it in 0.3 and 0.5 s; each time no hostapd, wpa_supplicant, dnsmasq, udhcpc or bridge was left and `wlan0` was down |
| Screen Cast's side of the network mod's CLI contract (`network up`, `network down`, `changed`, the state file) | host-tested (`mods/screencast/test/net_ask.test.ts`, against the network program built for the host) |
| Hub: lifecycle under `tgd`, IMU fan-out, the MCU stop on every exit path (I10) | host-tested with a fake MCU (`device/core/hub/test`); **not yet validated** on hardware |
| Hub socket from the ADB shell (`su`) in a permissive session | **validated on hardware** (under enforcing `su` may not connect) |
| PC Display head tracking through the hub | host-tested (`mods/pcdisplay/test`); **not yet validated** on hardware |
| Web app on hardware (connect, install, remote, PC Display panel) | **not yet tested** |
| `tgd usb switch` in a host session (`ctl.loadrc` of `boot.rc` and the switch from the session's domain; the page reconnecting without a new device choice) | **validated on hardware** from an init service (`tinkerglass_usbswitch`): `ctl.loadrc` of `boot.rc` and the function setup work from the session's domain, the mode binds in about 0.2 s, ADB is back in it. A first try from a detached child of the ADB shell hung the goggles (init's `stop adbd` kills adbd's whole cgroup between `none` and `tinkerglass`: USB unbound, screen dark until a power-cycle, the unsynced boot trigger lost). A session started from the shell dies with adbd as well, so the host switches before it starts one or starts it again afterwards |
| USB mode at boot start (control 0/1, video; ADB without DUML), BACK bypass leaves stock USB, `tg stop`/install keep USB, `tg-usbd` restart | **validated on hardware** under enforcing (fw 01.00.1600, Windows 11 host); Linux and macOS hosts **not yet tested** |
| The permissive switch (`tgd boot` and the host) | covers the kernel's checks only: init's property service keeps enforcing, so the shell can't change the USB mode or other protected properties |
| WiFi mod agent (`wifi_agent`): `insmod sprdwl_ng.ko`, `wpa_supplicant` with the mod's config, `udhcpc` on wlan0 | **not yet validated** on hardware. The agent lives at `mods/wifi/agent/wifi_agent.c` and runs from the mod's own domain, which has no rules for `insmod`/`wpa_supplicant` under enforcing SELinux — expected to need `tg start --permissive` the first time. Driver is Unisoc UWE5622 (sprdwl_ng present in `/system/lib/modules`, not loaded by default). |
| Recon probes (`camera_probe`, `font_probe`, `duml_probe`) | **not yet run on hardware**. All three are read-only: V4L2 `VIDIOC_SUBDEV_G_FMT`, `/proc/<pid>/maps`, `/proc/<pid>/fd`. No `S_FMT`, no opens of devices another process holds. Safe to run under enforcing. |
| Install over the control link (`Install` request: `core.link` runs the running version's `tgd commit <stage>`) | host-tested (`device/core/link/test`: path checks, tgd's error text, one install at a time) against a stand-in `tgd`; **not yet validated** on hardware. Open questions there: whether `commit` from `core.link`'s domain can remount `/vendor` under enforcing, and the PC side still sends its own local staging path (the bundle is not yet pushed into the goggles' stage, so a real request is refused) |
