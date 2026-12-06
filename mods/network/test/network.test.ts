import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import manifest from "../mod.json" with { type: "json" };

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const SRC = resolve(HERE, "../src");
const SDK = resolve(HERE, "../../../device/sdk");
const TMP = mkdtempSync(join(tmpdir(), "network-"));
const BIN = join(TMP, "wifi_driver");
// the holder is found by its comm, the program's name
const CLI = join(TMP, "network");

before(() => {
  const flags = ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-DTG_WIFI_HOST_TEST", "-I", SDK, "-I", SRC];
  const units = readdirSync(SRC).filter((f) => f.endsWith(".c")).map((f) => join(SRC, f));
  execFileSync("cc", [...flags, "-o", BIN, ...units.filter((f) => !f.endsWith("net_main.c")), join(HERE, "wifi_driver.c")]);
  execFileSync("cc", [...flags, "-o", CLI, ...units]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

/** a process of ours in the fake /proc: its name, start time (field 22 of stat) and config on the command line */
interface Proc { comm: string; start: number; conf?: boolean }

interface Env { root: string; run: string; log: string; conf: string }

let seq = 0;
function fakeRoot(opts: { iface?: boolean; conf?: string; procs?: Record<string, string | Proc>; pidfiles?: Record<string, string>; boardIni?: boolean } = {}): Env {
  const root = join(TMP, `r${seq++}`);
  const run = join(root, "run");
  mkdirSync(run, { recursive: true });
  if (opts.iface !== false) mkdirSync(join(root, "sys/class/net/wlan0/phy80211"), { recursive: true });
  mkdirSync(join(root, "sys/class/net/rndis0"), { recursive: true });
  mkdirSync(join(root, "vendor/firmware"), { recursive: true });
  mkdirSync(join(root, "dry"), { recursive: true });
  writeFileSync(join(root, "dry/hostapd_cli"), "state=ENABLED\n");
  writeFileSync(join(root, "dry/wpa_cli"), "wpa_state=COMPLETED\n");
  writeFileSync(join(root, "vendor/firmware/wifi_board_ww.ini"), "world\n");
  if (opts.boardIni) {
    mkdirSync(join(root, "data/misc/wifi"), { recursive: true });
    writeFileSync(join(root, "data/misc/wifi/wifi_board_config.ini"), "dji\n");
  }
  for (const [pid, p] of Object.entries(opts.procs ?? {})) {
    const proc: Proc = typeof p === "string" ? { comm: p, start: 4242 } : p;
    mkdirSync(join(root, "proc", pid), { recursive: true });
    writeFileSync(join(root, "proc", pid, "comm"), proc.comm + "\n");
    // comm in parentheses may hold spaces and parentheses: fields after the last ")" count
    const rest = Array.from({ length: 18 }, (_, i) => (i === 17 ? String(proc.start) : "0")).join(" ");
    writeFileSync(join(root, "proc", pid, "stat"), `${pid} (${proc.comm} (x) y) S 1 ${rest}\n`);
    const args = proc.conf ? ["-B", join(run, `${proc.comm}.conf`)] : ["-B", "/data/misc/wifi/other.conf"];
    writeFileSync(join(root, "proc", pid, "cmdline"), [`/system/bin/${proc.comm}`, ...args].join("\0") + "\0");
  }
  for (const [name, pid] of Object.entries(opts.pidfiles ?? {})) writeFileSync(join(run, name), pid + "\n");
  const conf = join(root, "network.conf");
  if (opts.conf !== undefined) writeFileSync(conf, opts.conf);
  return { root, run, log: join(root, "commands.log"), conf };
}

const envOf = (e: Env) => ({ PATH: process.env.PATH, TG_WIFI_ROOT: e.root, TG_RUN_DIR: e.run, TG_WIFI_DRY_RUN: e.log, TG_CONFIG_FILE: e.conf });

function drive(e: Env, ...args: string[]): string[] {
  return driveEnv(e, {}, ...args);
}

function driveEnv(e: Env, env: Record<string, string>, ...args: string[]): string[] {
  const r = spawnSync(BIN, args, { env: { ...envOf(e), ...env }, timeout: 20000 });
  assert.equal(r.status, 0, r.stderr.toString());
  return r.stdout.toString().trim().split("\n");
}

const statModeOf = (p: string) => statSync(p).mode & 0o777;
const commands = (e: Env) => (existsSync(e.log) ? readFileSync(e.log, "utf8").replaceAll(e.root, "<root>").trim().split("\n") : []);
const file = (e: Env, name: string) => readFileSync(join(e.run, name), "utf8");

test("config: defaults (mod.json's) without a file; valid values; bad ones fall back; first duplicate wins", () => {
  const d = Object.fromEntries(Object.entries(manifest.config).map(([k, f]) => [k, f.default]));
  const defaults = `mode=0 ssid=${d.ssid} psk=${d.psk} channel=${d.channel}`;
  assert.equal(d.mode, "off");
  assert.deepEqual(drive(fakeRoot(), "config"), [defaults]);
  const e = fakeRoot({ conf: "mode=join\nssid=My Home\npsk=\nchannel=20\nssid=other\n" });
  assert.deepEqual(drive(e, "config"), ["mode=2 ssid=My Home psk= channel=13"]);
  const f = fakeRoot({ conf: "mode=bogus\nchannel=x\nmode=ap\r\n" });
  assert.deepEqual(drive(f, "config"), [defaults]);
});

test("AP: hostapd and dnsmasq configs, and the commands in order", () => {
  const e = fakeRoot({ conf: "mode=ap\nssid=Goggles 5\npsk=secret123\nchannel=11\n" });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.4.1"]);
  assert.equal(file(e, "hostapd.conf"),
    "interface=wlan0\ndriver=nl80211\nctrl_interface=/data/misc/wifi/sockets\nssid=Goggles 5\nhw_mode=g\nchannel=11\n" +
    "ieee80211n=1\nwmm_enabled=1\nauth_algs=1\nwpa=2\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\nwpa_passphrase=secret123\n");
  assert.equal(file(e, "dnsmasq.conf"),
    "interface=wlan0\nbind-interfaces\nport=0\nuser=root\ndhcp-authoritative\nno-resolv\nno-hosts\n" +
    "dhcp-range=192.168.4.50,192.168.4.150,255.255.255.0,12h\ndhcp-option=3\ndhcp-option=6\n" +
    `dhcp-leasefile=${e.run}/dnsmasq.leases\npid-file=${e.run}/dnsmasq.pid\n`);
  assert.equal(statModeOf(join(e.run, "hostapd.conf")), 0o600);
  assert.deepEqual(commands(e), [
    "/system/bin/ip addr flush dev wlan0",
    `/system/bin/hostapd -B <root>/run/hostapd.conf`,
    "/system/bin/hostapd_cli -p <root>/data/misc/wifi/sockets -i wlan0 status",
    "/system/bin/ip addr flush dev wlan0",
    "/system/bin/ip addr add 192.168.4.1/24 dev wlan0",
    "/system/bin/ip link set wlan0 up",
    `/system/bin/dnsmasq -C <root>/run/dnsmasq.conf`,
  ]);
});

test("AP: an empty psk is an open network", () => {
  const e = fakeRoot({ conf: "mode=ap\npsk=\n" });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.4.1"]);
  assert.ok(!file(e, "hostapd.conf").includes("wpa"));
});

test("JOIN: wpa_supplicant config, udhcpc with this program as its script, commands; open network uses key_mgmt=NONE", () => {
  const e = fakeRoot({ conf: "mode=join\nssid=Home Net\npsk=hunter2hunter2\n" });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.1.50"]);
  assert.equal(file(e, "wpa_supplicant.conf"),
    "ctrl_interface=/data/misc/wifi/sockets\nupdate_config=0\np2p_disabled=1\nap_scan=1\nnetwork={\nssid=\"Home Net\"\nscan_ssid=1\nkey_mgmt=WPA-PSK\npsk=\"hunter2hunter2\"\n}\n");
  assert.deepEqual(commands(e).slice(0, 4), [
    "/system/bin/ip addr flush dev wlan0",
    "/system/bin/ip link set wlan0 up",
    "/system/bin/wpa_supplicant -B -Dnl80211 -i wlan0 -c <root>/run/wpa_supplicant.conf",
    "/system/bin/wpa_cli -p <root>/data/misc/wifi/sockets -i wlan0 status",
  ]);
  assert.equal(commands(e)[4], `/system/xbin/busybox udhcpc -n -q -t 4 -T 3 -i wlan0 -s ${BIN}`);
  assert.equal(commands(e).length, 5);
  const o = fakeRoot({ conf: "mode=join\nssid=Cafe\npsk=\n" });
  drive(o, "up");
  assert.ok(file(o, "wpa_supplicant.conf").endsWith("scan_ssid=1\nkey_mgmt=NONE\n}\n"));
});

test("a running hostapd or wpa_supplicant is never touched: refused with its pid", () => {
  for (const comm of ["hostapd", "wpa_supplicant"]) {
    const e = fakeRoot({ conf: "mode=ap\n", procs: { 321: comm, 322: "dji_network" } });
    const [line] = drive(e, "up");
    assert.match(line, new RegExp(`^rc=-1 ${comm} is already running \\(pid 321\\).*nothing was touched`));
    assert.deepEqual(commands(e), []);
  }
});

test("bad ssid, psk and channel are refused before anything runs", () => {
  const e = fakeRoot();
  const bad: [string[], RegExp][] = [
    [["1", "x".repeat(33), "secret123", "6"], /ssid must be 1 to 32 bytes/],
    [["1", "", "secret123", "6"], /ssid must be 1 to 32 bytes/],
    [["1", "a\"b", "secret123", "6"], /ssid cannot contain/],
    [["2", "a\\b", "secret123", "6"], /ssid cannot contain/],
    [["1", "a\nb", "secret123", "6"], /ssid cannot contain/],
    [["1", "net", "short", "6"], /psk must be empty/],
    [["1", "net", "x".repeat(64), "6"], /psk must be empty/],
    [["2", "net", "pass\"word1", "6"], /psk cannot contain/],
    [["1", "net", "secret123", "14"], /channel must be 1 to 13/],
    [["1", "net", "secret123", "0"], /channel must be 1 to 13/],
  ];
  for (const [args, re] of bad) assert.match(drive(e, "cfg", ...args)[0], re);
  assert.equal(drive(e, "cfg", "2", "net", "secret123", "99")[0].slice(0, 5), "rc=0 ");
  assert.deepEqual(commands(e).filter((l) => l.includes("hostapd")), []);
});

test("without an interface: the board ini is created once, never over DJI's, then the module is loaded", () => {
  const e = fakeRoot({ iface: false, conf: "mode=ap\n" });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.4.1"]);
  assert.equal(readFileSync(join(e.root, "data/misc/wifi/wifi_board_config.ini"), "utf8"), "world\n");
  assert.deepEqual(commands(e).slice(0, 2), [
    "/system/bin/insmod /system/lib/modules/cfg80211.ko",
    "/system/bin/insmod /system/lib/modules/sprdwl_ng.ko",
  ]);
  const d = fakeRoot({ iface: false, boardIni: true, conf: "mode=ap\n" });
  drive(d, "up");
  assert.equal(readFileSync(join(d.root, "data/misc/wifi/wifi_board_config.ini"), "utf8"), "dji\n");
  const loaded = fakeRoot({ iface: false, conf: "mode=ap\n" });
  mkdirSync(join(loaded.root, "sys/module/sprdwl_ng"), { recursive: true });
  mkdirSync(join(loaded.root, "sys/module/cfg80211"), { recursive: true });
  drive(loaded, "up");
  assert.ok(!commands(loaded).some((l) => l.includes("insmod")));
});

test("stale daemons of ours are stopped by pidfile first; a foreign process of the same name is not", () => {
  const ours = (comm: string): Proc => ({ comm, start: 777, conf: true });
  const e = fakeRoot({ conf: "mode=ap\n", procs: { 555: ours("hostapd"), 556: ours("dnsmasq"), 600: "sh" }, pidfiles: { "hostapd.pid": "555 777", "dnsmasq.pid": "556 777", "wpa_supplicant.pid": "600 777" } });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.4.1"]);
  assert.deepEqual(commands(e).slice(0, 2), ["kill hostapd 555", "kill dnsmasq 556"]);
  assert.ok(!commands(e).some((l) => l.includes("kill") && l.includes("600")));
});

test("a pidfile does not prove ownership: a reused pid (other start time), DJI's config or no start time is never signalled", () => {
  const cases: [string, Proc | string, string][] = [
    ["start time differs", { comm: "hostapd", start: 999, conf: true }, "555 777"],
    ["not our config", { comm: "hostapd", start: 777 }, "555 777"],
    ["no start time recorded", { comm: "hostapd", start: 777, conf: true }, "555"],
  ];
  for (const [why, proc, pidfile] of cases) {
    const e = fakeRoot({ conf: "mode=ap\n", procs: { 555: proc }, pidfiles: { "hostapd.pid": pidfile } });
    const [line] = drive(e, "up");
    assert.match(line, /^rc=-1 hostapd is already running \(pid 555\)/, why);
    assert.deepEqual(commands(e), [], why);
    assert.ok(!existsSync(join(e.run, "hostapd.pid")), why);
  }
});

test("down is idempotent; it touches the interface only when we brought it up; configs with the psk are removed", () => {
  const idle = fakeRoot({ conf: "mode=ap\n" });
  assert.deepEqual(drive(idle, "down"), ["down"]);
  assert.deepEqual(commands(idle), []);
  const e = fakeRoot({ conf: "mode=ap\n" });
  drive(e, "updown");
  const cmds = commands(e);
  assert.deepEqual(cmds.slice(-2), ["/system/bin/ip addr flush dev wlan0", "/system/bin/ip link set wlan0 down"]);
  assert.equal(cmds.filter((l) => l.endsWith("link set wlan0 down")).length, 1);
  for (const f of ["hostapd.conf", "dnsmasq.conf", "wpa_supplicant.conf"]) assert.ok(!existsSync(join(e.run, f)));
  const stale = fakeRoot({ procs: { 555: { comm: "hostapd", start: 777, conf: true } }, pidfiles: { "hostapd.pid": "555 777" } });
  drive(stale, "down");
  assert.deepEqual(commands(stale), ["kill hostapd 555", "/system/bin/ip addr flush dev wlan0", "/system/bin/ip link set wlan0 down"]);
  assert.ok(!existsSync(join(stale.run, "hostapd.pid")));
});

test("down with stale pidfiles leaves the interface alone, and so does a foreign hostapd (DJI's Wi-Fi)", () => {
  const gone = fakeRoot({ pidfiles: { "hostapd.pid": "555 777", "wpa_supplicant.pid": "556 777" } });
  drive(gone, "down");
  assert.deepEqual(commands(gone), []);
  assert.ok(!existsSync(join(gone.run, "hostapd.pid")));
  const reused = fakeRoot({ procs: { 555: { comm: "hostapd", start: 999 } }, pidfiles: { "hostapd.pid": "555 777" } });
  drive(reused, "down");
  assert.deepEqual(commands(reused), []);
  const both = fakeRoot({ procs: { 555: { comm: "hostapd", start: 777, conf: true }, 600: "wpa_supplicant" }, pidfiles: { "hostapd.pid": "555 777" } });
  drive(both, "down");
  assert.deepEqual(commands(both), ["kill hostapd 555"]);
});

test("udhcpc's script: bound and renew set the leased address, deconfig clears it, the rest changes nothing", () => {
  const e = fakeRoot();
  const lease = { interface: "wlan0", ip: "192.168.1.50" };
  assert.deepEqual(driveEnv(e, { ...lease, mask: "16" }, "dhcp", "bound"), ["rc=0"]);
  assert.deepEqual(driveEnv(e, { ...lease, mask: "x" }, "dhcp", "renew"), ["rc=0"]);
  assert.deepEqual(driveEnv(e, lease, "dhcp", "deconfig"), ["rc=0"]);
  assert.deepEqual(commands(e), [
    "/system/bin/ip addr flush dev wlan0", "/system/bin/ip addr add 192.168.1.50/16 dev wlan0",
    "/system/bin/ip addr flush dev wlan0", "/system/bin/ip addr add 192.168.1.50/24 dev wlan0",
    "/system/bin/ip addr flush dev wlan0",
  ]);
  const q = fakeRoot();
  for (const ev of ["leasefail", "nak"]) assert.deepEqual(driveEnv(q, lease, "dhcp", ev), ["rc=0"]);
  assert.deepEqual(driveEnv(q, { ip: "1.2.3.4" }, "dhcp", "bound"), ["rc=1"]);
  assert.deepEqual(driveEnv(q, {}, "dhcp", "toggle"), ["rc=-1"]);
  assert.deepEqual(commands(q), []);
});

// the real runner: TG_WIFI_DRY_RUN unset
function runner(e: Env, ...args: string[]) {
  const t0 = Date.now();
  const lines = driveEnv(e, { TG_WIFI_DRY_RUN: "" }, "run", ...args);
  return { lines, ms: Date.now() - t0 };
}

test("a command's exit status and output (stdout and stderr, first line in the message)", () => {
  const e = fakeRoot();
  assert.deepEqual(runner(e, "2000", "0", "0", "1", "/bin/sh", "-c", "echo out; echo err >&2; exit 3").lines,
    ["rc=3", "out=out", "err", "err=the command failed (exit 3): out"]);
  assert.deepEqual(runner(e, "2000", "0", "0", "1", join(e.root, "missing")).lines.slice(0, 1), ["rc=127"]);
});

test("a command past its timeout is killed with its process group", () => {
  const e = fakeRoot();
  const pidfile = join(e.root, "bg.pid");
  const r = runner(e, "300", "0", "0", "0", "/bin/sh", "-c", `sleep 30 & echo $! > ${pidfile}; wait`);
  assert.deepEqual(r.lines, ["rc=-2", "err=the command failed (timed out after 300 ms)"]);
  assert.ok(r.ms < 5000, `took ${r.ms} ms`);
  const bg = Number(readFileSync(pidfile, "utf8"));
  assert.throws(() => process.kill(bg, 0));
});

test("a stop kills a stoppable command only; a command whose output is not wanted leaves wifi.out alone", () => {
  const e = fakeRoot();
  const out = join(e.run, "wifi.out");
  writeFileSync(out, "udhcpc: started\n");
  const stopped = runner(e, "10000", "1", "1", "0", "/bin/sh", "-c", "sleep 30");
  assert.deepEqual(stopped.lines, ["rc=-4", "err=the command failed (interrupted)"]);
  assert.ok(stopped.ms < 5000, `took ${stopped.ms} ms`);
  assert.deepEqual(runner(e, "10000", "0", "1", "0", "/bin/sh", "-c", "echo noise; sleep 0.2; exit 0").lines, ["rc=0"]);
  assert.equal(readFileSync(out, "utf8"), "udhcpc: started\n");
});

function cli(e: Env, ...args: string[]) {
  const r = spawnSync(CLI, args, { env: envOf(e), timeout: 20000 });
  return { code: r.status, out: r.stdout.toString(), err: r.stderr.toString() };
}

const fields = (text: string) => Object.fromEntries(text.trim().split("\n").map((l) => [l.slice(0, l.indexOf("=")), l.slice(l.indexOf("=") + 1)]));
const running = (pid: number) => { try { process.kill(pid, 0); return true; } catch { return false; } };
async function until(what: string, ok: () => boolean) {
  for (let i = 0; i < 100 && !ok(); i++) await new Promise((r) => setTimeout(r, 50));
  assert.ok(ok(), what);
}
const startTime = (pid: number) => Number(readFileSync(`/proc/${pid}/stat`, "utf8").replace(/^.*\) /, "").split(" ")[19]);
const stateFile = (e: Env) => join(e.run, "network.state");
const withoutChanged = (s: Record<string, string>) => Object.fromEntries(Object.entries(s).filter(([k]) => k !== "changed"));

test("CLI: up ap prints the state, leaves a holder process and the state file; up again changes nothing; down ends it", () => {
  const e = fakeRoot({ conf: "mode=ap\nssid=Goggles 5\npsk=secret123\n" });
  const up = cli(e, "up");
  assert.equal(up.code, 0, up.err);
  const s = fields(up.out);
  assert.deepEqual({ ...s, pid: "", since: "" },
    { state: "up", link: "wifi", mode: "ap", pid: "", interface: "wlan0", address: "192.168.4.1", ssid: "Goggles 5", since: "", changed: "1" });
  const pid = Number(s.pid);
  assert.ok(running(pid));
  assert.equal(readFileSync(`/proc/${pid}/comm`, "utf8").trim(), "network");
  const stored = fields(readFileSync(stateFile(e), "utf8"));
  assert.match(stored.start, /^[1-9]\d*$/);
  assert.equal(stored.start, String(startTime(pid)));
  assert.deepEqual({ ...stored, start: undefined }, { ...withoutChanged(s), start: undefined });
  assert.ok(!("start" in s));
  assert.ok(!readFileSync(stateFile(e), "utf8").includes("secret123"));
  assert.equal(statModeOf(stateFile(e)), 0o644);
  const before = commands(e).length;

  const again = cli(e, "up");
  assert.equal(again.code, 0);
  assert.deepEqual(fields(again.out), { ...s, changed: "0" });
  assert.equal(cli(e, "up", "ap").code, 0);
  const other = cli(e, "up", "join");
  assert.equal(other.code, 1);
  assert.match(other.err, /already up as ap: run `network down` before `network up join`/);
  assert.equal(commands(e).length, before);

  assert.deepEqual(fields(cli(e, "status").out), { ...withoutChanged(s), configured: "ap" });
  const json = JSON.parse(cli(e, "status", "--json").out);
  assert.deepEqual(json, { state: "up", link: "wifi", mode: "ap", pid, interface: "wlan0", address: "192.168.4.1", ssid: "Goggles 5", since: Number(s.since), configured: "ap" });

  const down = cli(e, "down");
  assert.equal(down.out.trim(), "down");
  assert.ok(!running(pid));
  assert.ok(!existsSync(stateFile(e)));
  assert.deepEqual(commands(e).slice(-2), ["/system/bin/ip addr flush dev wlan0", "/system/bin/ip link set wlan0 down"]);
  assert.equal(commands(e).filter((l) => l.endsWith("link set wlan0 down")).length, 1);
  assert.equal(cli(e, "down").out.trim(), "already down");
  assert.equal(fields(cli(e, "status").out).state, "down");
  assert.deepEqual(JSON.parse(cli(e, "status", "--json").out),
    { state: "down", link: null, mode: null, pid: null, interface: null, address: null, ssid: null, since: null, configured: "ap" });
});

test("CLI: up join takes the configured network; an explicit mode overrides the configured one", () => {
  const e = fakeRoot({ conf: "mode=join\nssid=Home Net\npsk=hunter2hunter2\n" });
  const up = fields(cli(e, "up").out);
  assert.equal(up.mode, "join");
  assert.equal(up.address, "192.168.1.50");
  assert.equal(cli(e, "down").out.trim(), "down");
  const ap = fields(cli(e, "up", "ap").out);
  assert.equal(ap.mode, "ap");
  assert.equal(ap.ssid, "Home Net");
  cli(e, "down");
});

test("CLI: mode off does nothing (exit 3); bad usage is exit 2", () => {
  const e = fakeRoot();
  const r = cli(e, "up");
  assert.equal(r.code, 3);
  assert.match(r.err, /mode is off/);
  assert.deepEqual(commands(e), []);
  assert.ok(!existsSync(stateFile(e)));
  assert.equal(cli(e).code, 2);
  assert.equal(cli(e, "up", "both").code, 2);
  assert.equal(cli(e, "status", "--yaml").code, 2);
  assert.equal(fields(cli(e, "status").out).configured, "off");
});

test("CLI: DJI's Wi-Fi running refuses with exit 1 and leaves no state", () => {
  const e = fakeRoot({ conf: "mode=ap\n", procs: { 321: "hostapd" } });
  const r = cli(e, "up");
  assert.equal(r.code, 1);
  assert.match(r.err, /hostapd is already running \(pid 321\).*nothing was touched/);
  assert.ok(!existsSync(stateFile(e)));
  assert.deepEqual(commands(e), []);
});

test("CLI: a failed bring-up leaves no state; a bad name is refused before anything runs", () => {
  const e = fakeRoot({ conf: "mode=join\nssid=a\"b\n" });
  const r = cli(e, "up");
  assert.equal(r.code, 1);
  assert.match(r.err, /ssid cannot contain/);
  assert.ok(!existsSync(stateFile(e)));
  assert.deepEqual(commands(e), []);
});

test("CLI: a link that fails while it comes up is undone and leaves no state", () => {
  const e = fakeRoot({ conf: "mode=join\nssid=Home Net\npsk=hunter2hunter2\n" });
  writeFileSync(join(e.root, "dry/wpa_cli"), "wpa_state=SCANNING\n");
  const r = cli(e, "up");
  assert.equal(r.code, 1);
  assert.match(r.err, /wpa_supplicant exited right after starting/);
  assert.ok(!existsSync(stateFile(e)));
  assert.ok(!existsSync(join(e.run, "wpa_supplicant.conf")));
  assert.equal(commands(e).at(-1), "/system/bin/ip link set wlan0 down");
});

test("CLI: SIGTERM to the holder takes the link down; a holder whose state names another process leaves it alone", async () => {
  const e = fakeRoot({ conf: "mode=ap\n" });
  const pid = Number(fields(cli(e, "up").out).pid);
  process.kill(pid, "SIGTERM");
  await until("holder exited", () => !running(pid));
  assert.ok(!existsSync(stateFile(e)));
  assert.deepEqual(commands(e).slice(-2), ["/system/bin/ip addr flush dev wlan0", "/system/bin/ip link set wlan0 down"]);

  const f = fakeRoot({ conf: "mode=ap\n" });
  const second = Number(fields(cli(f, "up").out).pid);
  const text = readFileSync(stateFile(f), "utf8").replace(`pid=${second}`, "pid=1");
  writeFileSync(stateFile(f), text);
  await until("holder exited", () => !running(second));
  assert.ok(existsSync(stateFile(f)));
  assert.ok(!commands(f).some((l) => l.endsWith("link set wlan0 down")));
});

test("CLI: a stale state file (its process gone) reads as down and is replaced by up", () => {
  const e = fakeRoot({ conf: "mode=ap\n" });
  writeFileSync(stateFile(e), "state=up\nlink=wifi\nmode=join\npid=999999\ninterface=wlan0\naddress=1.2.3.4\nssid=x\nsince=1\n");
  assert.equal(fields(cli(e, "status").out).state, "down");
  const up = fields(cli(e, "up").out);
  assert.equal(up.mode, "ap");
  assert.equal(up.changed, "1");
  cli(e, "down");
});

test("CLI: toggle starts, then stops", () => {
  const e = fakeRoot({ conf: "mode=ap\n" });
  assert.equal(cli(e, "toggle").code, 0);
  assert.equal(fields(cli(e, "status").out).state, "up");
  assert.equal(cli(e, "toggle").out.trim(), "down");
  assert.equal(fields(cli(e, "status").out).state, "down");
});

test("CLI: a state whose pid now belongs to another process (other start time) reads as down and is never signalled", async () => {
  const e = fakeRoot({ conf: "mode=ap\n" });
  const pid = Number(fields(cli(e, "up").out).pid);
  const real = readFileSync(stateFile(e), "utf8");
  writeFileSync(stateFile(e), real.replace(/^start=.*$/m, "start=1"));
  assert.equal(fields(cli(e, "status").out).state, "down");
  assert.equal(cli(e, "down").out.trim(), "already down");
  assert.ok(running(pid), "down did not signal a process it cannot prove is the holder");
  // no start time at all (a state of an older build) is not a holder either
  writeFileSync(stateFile(e), real.replace(/^start=.*\n/m, ""));
  assert.equal(fields(cli(e, "status").out).state, "down");
  process.kill(pid, "SIGTERM");
  await until("holder exited", () => !running(pid));
});

test("CLI: two up at once on a stale state bring the link up once", async () => {
  const e = fakeRoot({ conf: "mode=ap\n" });
  writeFileSync(stateFile(e), "state=starting\nlink=wifi\nmode=ap\npid=999999\nstart=1\ninterface=\naddress=\nssid=\nsince=1\n");
  const run = () => new Promise<{ code: number | null; out: string }>((ok) => {
    const c = spawn(CLI, ["up"], { env: envOf(e) });
    let out = "";
    c.stdout.on("data", (d) => (out += d));
    c.on("close", (code) => ok({ code, out }));
  });
  const all = await Promise.all([run(), run(), run(), run()]);
  assert.deepEqual(all.map((r) => r.code), [0, 0, 0, 0]);
  assert.equal(all.filter((r) => /changed=1/.test(r.out)).length, 1);
  assert.equal(commands(e).filter((l) => l.includes("hostapd") && !l.includes("hostapd_cli")).length, 1);
  cli(e, "down");
});

test("CLI: SIGTERM to up at any point leaves either an up link or nothing, never a holder behind a failed up", async () => {
  for (let i = 0; i < 20; i++) {
    const e = fakeRoot({ conf: "mode=ap\n" });
    const c = spawn(CLI, ["up"], { env: envOf(e) });
    const done = new Promise<number | null>((ok) => c.on("close", (code) => ok(code)));
    await new Promise((ok) => setTimeout(ok, i * 3));
    c.kill("SIGTERM");
    const code = await done;
    await new Promise((ok) => setTimeout(ok, 400));
    if (code === 0) {
      assert.equal(fields(cli(e, "status").out).state, "up", `run ${i}`);
      cli(e, "down");
    } else {
      assert.ok(!existsSync(stateFile(e)), `run ${i}: exit ${code} left a state`);
    }
  }
});
