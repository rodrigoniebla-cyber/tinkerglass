// The settings check shared by the panel and `tg network`: it must refuse what the network program
// refuses (src/net_config.c) and nothing it takes.
import assert from "node:assert/strict";
import { test } from "node:test";
import { DEFAULTS, fromConfig, invalid, problems, pskState, toConfig } from "../web/settings.ts";

test("the name is 1 to 32 bytes of UTF-8, not characters", () => {
  assert.equal(invalid("ssid", "a".repeat(32)), null);
  assert.match(invalid("ssid", "a".repeat(33))!, /1 to 32 bytes \(this is 33\)/);
  assert.equal(invalid("ssid", "é".repeat(16)), null);                // 32 bytes
  assert.match(invalid("ssid", `${"é".repeat(16)}a`)!, /this is 33/);  // 17 characters, 33 bytes
  assert.match(invalid("ssid", "日本語".repeat(4))!, /this is 36/);
  assert.match(invalid("ssid", "")!, /1 to 32 bytes/);
  assert.equal(invalid("ssid", "my net 5G"), null);
});

test("names and passwords with quotes, backslashes or control characters are refused", () => {
  for (const bad of ['a"b', "a\\b", "a\nb", "a\tb", "a\x7fb", "a\x00b"]) {
    assert.match(invalid("ssid", bad)!, /quotes, backslashes or control/, JSON.stringify(bad));
    assert.match(invalid("psk", `${bad}cdefgh`)!, /quotes, backslashes, control/, JSON.stringify(bad));
  }
  assert.equal(invalid("ssid", "it's"), null);
  assert.equal(invalid("psk", "it's fine!"), null);
});

test("a password is empty (open) or 8 to 63 printable ASCII characters", () => {
  assert.equal(invalid("psk", ""), null);
  assert.match(invalid("psk", "a".repeat(7))!, /8 to 63 characters \(this is 7\)/);
  assert.equal(invalid("psk", "a".repeat(8)), null);
  assert.equal(invalid("psk", "a".repeat(63)), null);
  assert.match(invalid("psk", "a".repeat(64))!, /this is 64/);
  assert.match(invalid("psk", "pässwört")!, /non-ASCII/);
});

test("the hotspot channel is 1 to 13; the mode off, ap or join", () => {
  assert.match(invalid("channel", "0")!, /1 to 13/);
  assert.equal(invalid("channel", "1"), null);
  assert.equal(invalid("channel", "13"), null);
  assert.match(invalid("channel", "14")!, /1 to 13/);
  assert.match(invalid("channel", "6.5")!, /1 to 13/);
  assert.match(invalid("channel", "")!, /1 to 13/);
  assert.match(invalid("mode", "hotspot")!, /must be off, ap or join/);
  assert.equal(invalid("mode", "join"), null);
});

test("stored values read as the program reads them", () => {
  assert.deepEqual(fromConfig({}), DEFAULTS);
  assert.deepEqual(fromConfig({ mode: "join", ssid: "home", psk: "", channel: "20" }), { mode: "join", ssid: "home", psk: "", channel: 13 });
  assert.equal(fromConfig({ mode: "mesh" }).mode, "off");
  assert.equal(fromConfig({ channel: "x" }).channel, DEFAULTS.channel);
  assert.deepEqual(toConfig({ mode: "ap", channel: 11 }), { mode: "ap", channel: "11" });
  assert.deepEqual(problems({ ...DEFAULTS, psk: "short", channel: 14 }), { psk: invalid("psk", "short"), channel: invalid("channel", "14") });
});

test("the password state", () => {
  assert.equal(pskState(DEFAULTS.psk), "default");
  assert.equal(pskState(""), "open");
  assert.equal(pskState("correct horse"), "set");
});
