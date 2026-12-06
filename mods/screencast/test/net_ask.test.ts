// The bridge's side of the network mod's CLI contract (bridge/net_ask.c), against the network program
// itself built for the host with its dry run (mods/network/test).
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const SDK = resolve(HERE, "../../../device/sdk");
const NET = resolve(HERE, "../../network/src");
const TMP = mkdtempSync(join(tmpdir(), "net-ask-"));
const ASK = join(TMP, "ask");
const PROGRAM = join(TMP, "network");

before(() => {
  const flags = ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-I", SDK];
  execFileSync("cc", [...flags, "-DTG_WIFI_HOST_TEST", "-I", NET, "-o", PROGRAM, ...readdirSync(NET).filter((f) => f.endsWith(".c")).map((f) => join(NET, f))]);
  execFileSync("cc", [...flags, "-I", resolve(HERE, "../bridge"), "-o", ASK, resolve(HERE, "../bridge/net_ask.c"), join(HERE, "net_ask_driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

let seq = 0;
function goggles(networkConf: string) {
  const root = join(TMP, `g${seq++}`);
  mkdirSync(join(root, "sys/class/net/wlan0/phy80211"), { recursive: true });
  mkdirSync(join(root, "dry"), { recursive: true });
  writeFileSync(join(root, "dry/hostapd_cli"), "state=ENABLED\n");
  mkdirSync(join(root, "run/screencast"), { recursive: true });
  mkdirSync(join(root, "config"), { recursive: true });
  writeFileSync(join(root, "config/network.conf"), networkConf);
  // the bridge's own environment, as tgd sets it for Screen Cast
  const env = {
    PATH: process.env.PATH, TG_NETWORK_BIN: PROGRAM, TG_RUN_ROOT: join(root, "run"), TG_RUN_DIR: join(root, "run/screencast"),
    TG_CONFIG_FILE: join(root, "config/screencast.conf"), TG_MOD_ID: "screencast", TG_WIFI_ROOT: root, TG_WIFI_DRY_RUN: join(root, "commands.log"),
  };
  const ask = (what: string) => {
    const r = spawnSync(ASK, [what], { env, timeout: 20000 });
    assert.equal(r.status, 0, r.stderr.toString());
    return r.stdout.toString().trim();
  };
  return { root, ask };
}

test("mode off: the bridge does not ask for the network", () => {
  const g = goggles("mode=off\n");
  assert.equal(g.ask("wanted"), "wanted=0");
  assert.equal(g.ask("up"), "rc=-1 err=mode is off: set Mode in the Network settings, or run `network up ap` or `network up join`");
});

test("the program runs with the network mod's run dir and config; up reports the link, changed only the first time", () => {
  const g = goggles("mode=ap\nssid=Goggles\n");
  assert.equal(g.ask("wanted"), "wanted=1");
  assert.equal(g.ask("up"), "rc=0 link=wifi mode=ap if=wlan0 ip=192.168.4.1 changed=1");
  assert.ok(existsSync(join(g.root, "run/network/network.state")));
  assert.ok(existsSync(join(g.root, "run/network/hostapd.conf")));
  assert.ok(!existsSync(join(g.root, "run/screencast/hostapd.conf")));
  assert.equal(g.ask("up"), "rc=0 link=wifi mode=ap if=wlan0 ip=192.168.4.1 changed=0");
  assert.equal(g.ask("down"), "down");
  assert.ok(!existsSync(join(g.root, "run/network/network.state")));
});

test("a refusal comes back as the network program's reason", () => {
  const g = goggles("mode=join\nssid=a\"b\n");
  assert.equal(g.ask("up"), "rc=-1 err=ssid cannot contain quotes, backslashes or control characters");
});
