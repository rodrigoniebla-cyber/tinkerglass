// wifi_agent's input validation: country, SSID and PSK rules. The validators run
// before any filesystem / insmod call, so they're testable on the host without
// touching /data/misc/wifi, /proc/modules or the SDIO driver.
//
// The rest of the recipe (mkdir, insmod, wpa_supplicant, udhcpc) is Linux + root
// + a real UWE5622 chipset, so it's covered by the docs/safety.md "not yet
// validated" note, not by this test.
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { hostC } from "../../../host/testing.ts";

const { after, before, test } = hostC;

const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = mkdtempSync(join(tmpdir(), "wifi-agent-"));
const BIN = join(TMP, "wifi_agent");

before(() => {
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-std=gnu11",
    "-o", BIN, resolve(HERE, "../agent/wifi_agent.c"),
  ]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

function runAgent(args: string[]): { status: number; stderr: string; stdout: string } {
  const r = spawnSync(BIN, args, { encoding: "utf8" });
  return { status: r.status ?? -1, stderr: r.stderr, stdout: r.stdout };
}

test("rejects bad usage", () => {
  // no subcommand
  assert.equal(runAgent([]).status, 2);
  // up without ssid
  assert.equal(runAgent(["up", "US"]).status, 1);
});

test("rejects bad country codes", () => {
  // lowercase
  assert.equal(runAgent(["up", "us", "myssid"]).status, 1);
  // wrong length
  assert.equal(runAgent(["up", "USA", "myssid"]).status, 1);
  // XX is explicitly reserved
  assert.equal(runAgent(["up", "XX", "myssid"]).status, 1);
  // digits
  assert.equal(runAgent(["up", "U1", "myssid"]).status, 1);
  // empty
  assert.equal(runAgent(["up", "", "myssid"]).status, 1);
});

test("rejects bad SSIDs", () => {
  // empty
  assert.equal(runAgent(["up", "US", ""]).status, 1);
  // too long (33 bytes)
  const long = "a".repeat(33);
  assert.equal(runAgent(["up", "US", long]).status, 1);
  // double quote breaks the conf format
  assert.equal(runAgent(["up", "US", 'bad"quote']).status, 1);
  // backslash
  assert.equal(runAgent(["up", "US", "bad\\slash"]).status, 1);
  // control char (newline would let an attacker inject a second network={} block)
  assert.equal(runAgent(["up", "US", "bad\nline"]).status, 1);
});

test("rejects bad PSKs", () => {
  // too short (7 bytes; WPA minimum is 8)
  assert.equal(runAgent(["up", "US", "myssid", "short7x"]).status, 1);
  // too long (64 bytes; WPA passphrase max is 63)
  const long = "a".repeat(64);
  assert.equal(runAgent(["up", "US", "myssid", long]).status, 1);
  // backslash
  assert.equal(runAgent(["up", "US", "myssid", "bad\\slash1"]).status, 1);
  // control char
  assert.equal(runAgent(["up", "US", "myssid", "bad\nline1"]).status, 1);
});

test("down and status don't crash with no state", () => {
  // These paths read /proc/modules and /data/misc/wifi, both absent on the host.
  // They should exit nonzero (or 0 for a successful "nothing to do"), never segfault.
  const down = runAgent(["down"]);
  assert.notEqual(down.status, -1);
  const status = runAgent(["status"]);
  assert.notEqual(status.status, -1);
});
