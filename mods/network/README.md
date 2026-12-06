# Network

The goggles on a network, for other mods: Screen Cast streams over it. Other mods ask this one for
a link instead of running radio code themselves.

- **ap**: the goggles host a WPA2 hotspot `ssid` (default `tinkerglass`, password `psk`, default
  `tinkerglass`) on 2.4 GHz channel `channel` (1 to 13, default 6, Wi-Fi 4), address
  `192.168.4.1/24`, DHCP 192.168.4.50 to .150 from dnsmasq. No gateway or DNS is handed out, so a
  PC keeps its own internet route.
- **join**: the goggles join the Wi-Fi network `ssid` (2.4 or 5 GHz) with `psk` (empty: open) and
  take an address by DHCP (busybox udhcpc, no default route is added).
- **DJI's Wi-Fi comes first**: `dji_network` owns the radio while the goggles' own Wi-Fi is on.
  While a hostapd or wpa_supplicant not ours runs, `up` refuses with its pid and touches nothing.
  It stops only the processes it started (pidfiles in its run directory) and leaves the driver
  loaded.
- **Security**: the default hotspot password is public; change `psk` (8 to 63 ASCII characters).
  Names and passwords with quotes, backslashes or control characters are refused rather than
  escaped.

## Settings (`tg network`, the app's Network panel, the goggles' settings)

| Key | Default | |
|---|---|---|
| `mode` | `off` | what More → Network and a consumer's plain `network up` bring up: `off`, `ap`, `join` |
| `ssid` | `tinkerglass` | 1 to 32 bytes, no quotes, backslashes or control characters |
| `psk` | `tinkerglass` | a secret setting: empty (open) or 8 to 63 printable ASCII characters, same exclusions |
| `channel` | `6` | `ap` only: 1 to 13 |

They apply the next time the link comes up. `tg network` and the panel check them as the program
does ([web/settings.ts](web/settings.ts)) and save nothing it would refuse; `tg config network` hides
the password unless `--show-secrets`. The goggles' settings app has the mode and channel, not the
name or password.

```sh
tg network                                        # show (the password only with --show-psk)
tg network --mode=ap --psk='a long passphrase' --channel=11
tg network --mode=join --ssid=home --psk='…'      # --psk= for an open network
tg network --mode=off
```

## The program: `mods/network/bin/network`

```
network up [ap|join]    bring the link up (the configured mode, or the one named) and wait for the address
network down            take it down
network status [--json]
network toggle          the menu entry: down when up, else up
```

Run it with the environment of a mod's program (`TG_RUN_DIR` = `$TG_RUN_ROOT/network`,
`TG_CONFIG_FILE` = `config/network.conf`); a program of another mod sets these two for the child.

`up` is idempotent: when the link is already up it changes nothing and prints the state with
`changed=0` (exit 1 only when a different mode was named: `network down` first). It returns once
the interface has its address (a hotspot in under a second, a join in 4 to 8 s; at most 20 s to
associate plus 15 s for DHCP) and leaves one process named `network` behind, the **holder**, whose
pid is in the state file. The holder takes the link down on SIGTERM (`network down`, or `tgd`
stopping the session, which stops every program of the install area) or when hostapd /
wpa_supplicant is gone. SIGTERM to `up` while it brings the link up undoes whatever it started.

Exit status: `0` done; `1` failed (the reason on stderr, lines starting `network: `); `2` usage; `3`
`up` without a mode while `mode` is `off` (nothing was touched). The same lines go to
`$TG_RUN_DIR/network.log` (the earlier run in `network.log.1`).

Stdout of `up` and `status` is the state file plus one line: `changed=0|1` for `up`,
`configured=off|ap|join` for `status`. `status --json` prints one object with the same fields
(`pid` and `since` as numbers, `null` when down). The password is never printed or stored in the
state.

### State file `$TG_RUN_ROOT/network/network.state`

`key=value` lines, mode 0644, replaced atomically:

```
state=up                 starting | up (the file is absent or stale when down)
link=wifi                the kind of link (below)
mode=join                ap | join
pid=1234                 the holder; live when /proc/<pid>/comm is "network" and its start time is start
start=8812345            the holder's start time (field 22 of /proc/<pid>/stat); a reused pid has another
interface=wlan0
address=192.168.68.70    empty while starting
ssid=home
since=1764937000         unix seconds
```

A reader checks `state=up`, that `pid` is alive with comm `network` and the recorded `start`, and
uses `address`; `network status` does exactly that and reads the interface's current address. A file
whose process is gone (or whose pid another process has since been given) is stale: the next `up`
replaces it. `up` and `down` take an exclusive lock on `network.state.lock` while they decide what
the file means, and the file is published complete (`start=` is not in what the commands print).

### Asking for a link from another mod

Add `"requires": ["network"]` and run `$TG_PATH_CURRENT/mods/network/bin/network up` (fork/exec, no
shell; allow 40 s) and read stdout. Remember `changed=1` when you brought it up, and `network down`
only what you started. Screen Cast does this (`mods/screencast/bridge/net_ask.c`).

## Links

Each mode names a link kind (`src/net_link.c`): `ap` and `join` are **wifi**. The CLI, the state
file and the holder do not depend on the kind; a link is three functions: `up` (configure the
interface and its address, and serve DHCP where the goggles host the network; or the reason, with
everything undone), `down` (idempotent, also what an earlier run left) and `alive` (the holder polls
it). `ssid` in the state file is empty for a link that is not Wi-Fi.

**usb-ethernet** (the goggles as a USB Ethernet device, CDC NCM) is a possible second kind and not
implemented: a mode (`usb`), its settings and a link. The NCM function would come from core's USB
mode, which builds the gadget within the controller's endpoint budget (`device/runtime/boot/boot.rc`),
not from the link; how is still to be agreed with the maintainer. The link would configure the
interface that mode provides and serve DHCP on it; consumers would not change, they read the same
state. One link is up at a time: before a second one can be up beside Wi-Fi, each link needs its own
daemons, because `wifi_down()` stops every daemon recorded in the run directory and resets the
`wlan` interface.

## Wi-Fi bring-up

`src/wifi*.c`; paths, tools and timeouts under `wifi` in `contract/device.json`.

- When no `wlan*` interface exists it makes sure `/data/misc/wifi/wifi_board_config.ini` exists
  (copied once from `/vendor/firmware/wifi_board_ww.ini`; DJI's file is never replaced), loads
  `cfg80211.ko` and `sprdwl_ng.ko` and waits up to 10 s for the interface.
- hostapd and wpa_supplicant run as the `wifi` user with control sockets in
  `/data/misc/wifi/sockets`: the program hands them their config and records their pids itself
  (they cannot write a pidfile in its run directory).
- wpa_supplicant does not scan by itself on this driver: the program asks for a scan every 6 s
  until `wpa_state=COMPLETED`, at most 20 s ("wrong password or out of range" after that).
- The DHCP "script" of udhcpc is this program itself (`udhcpc -s`): no shell script to ship, and
  the leased address is set by the same code as the hotspot's.

## Tests

`test/network.test.ts` (Linux and a C compiler): the program built for the host with
`-DTG_WIFI_HOST_TEST`, a fake root (`TG_WIFI_ROOT`) and a command log (`TG_WIFI_DRY_RUN`): configs,
command order, refusals, board ini, stale daemons, down, the command runner (exit status, timeout,
stop), udhcpc's script, and the CLI contract (state file, holder, `changed`, exit codes, toggle,
`status --json`). `test/settings.test.ts`: the checks the app and `tg network` share. Screen Cast's
`test/net_ask.test.ts` runs its side of the contract against this program.
