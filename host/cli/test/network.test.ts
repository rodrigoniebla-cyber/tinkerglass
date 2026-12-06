import assert from "node:assert/strict";
import { test } from "node:test";
import { networkChanges, networkJson, networkText } from "../src/network.ts";
import { DEFAULTS } from "../../../mods/network/web/settings.ts";

const flags = (o: Record<string, string | true>) => new Map(Object.entries(o));

test("tg network turns flags into checked settings", () => {
  assert.deepEqual(networkChanges(flags({ mode: "join", ssid: "home net", psk: "", channel: "11", json: true })),
    { mode: "join", ssid: "home net", psk: "", channel: 11 });
  assert.throws(() => networkChanges(flags({ mode: "hotspot" })), /--mode must be off, ap or join/);
  assert.throws(() => networkChanges(flags({ psk: "short" })), /--psk must be empty .* or 8 to 63/);
  assert.throws(() => networkChanges(flags({ psk: true })), /--psk= for an open network/);
  assert.throws(() => networkChanges(flags({ ssid: "a".repeat(33) })), /--ssid must be 1 to 32 bytes/);
  assert.throws(() => networkChanges(flags({ channel: "14" })), /--channel must be 1 to 13/);
  assert.throws(() => networkChanges(flags({ password: "secret123" })), /unknown flag --password/);
  assert.throws(() => networkChanges(flags({ port: "47800" })), /unknown flag --port/);
});

test("the password is shown only when asked for", () => {
  const n = { ...DEFAULTS, mode: "ap" as const, psk: "my secret pass" };
  assert.doesNotMatch(networkText(n, false), /my secret pass/);
  assert.doesNotMatch(JSON.stringify(networkJson(n, false)), /my secret pass/);
  assert.equal(networkJson(n, false).pskState, "set");
  assert.match(networkText(n, true), /my secret pass/);
  assert.equal(networkJson(n, true).psk, "my secret pass");
  assert.match(networkText({ ...n, psk: DEFAULTS.psk }, false), /public default: change it/);
  assert.match(networkText(n, false), /address: {3}192\.168\.4\.1/);
  assert.equal(networkJson({ ...n, mode: "join" }, false).address, null);
});
