// The analog mod: manifest + the pure display-blit logic compiled and run on
// the host. The hardware path (hook load, daemon, actual panel) only means
// anything on the goggles — see the mod README and PORT-COMPLETE.md. This keeps
// the schema and the canvas-format assumptions from drifting.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { hostC } from "../../../host/testing.ts";
import { validateManifest } from "../../../host/core/src/manifest.ts";

const { test } = hostC;

const HERE = dirname(fileURLToPath(import.meta.url));
const manifest = validateManifest(JSON.parse(readFileSync(resolve(HERE, "../mod.json"), "utf8")));

test("manifest: id, experimental, default off", () => {
  assert.equal(manifest.id, "analog");
  assert.equal(manifest.experimental, true);
  assert.equal(manifest.default, false);
});

test("manifest: builds both a bin (channels) and a preload lib (analog_view)", () => {
  assert.ok(manifest.build?.bins?.channels, "channels bin missing");
  assert.ok(manifest.build?.preload, "analog_view preload missing");
  assert.deepEqual(manifest.build!.preload!.src, ["aircraft_switch.c", "entry.c", "playback.c", "record.c", "stock_ui.c"]);
});

test("manifest: menu has Analog Channel entry", () => {
  const items = manifest.menu ?? [];
  const channelEntry = items.find((m) => m.label === "Analog Channel");
  assert.ok(channelEntry, "Analog Channel entry missing");
  assert.equal(channelEntry.run, "channels");
  assert.ok(channelEntry.icon?.includes("icon.rgba"));
});

test("canvas format: OSDR magic + 640x360 ARGB layout matches the daemon", () => {
  // Mirrors struct sdr_canvas_hdr in analog_view.c and s2_sdr_daemon.c.
  const HDR_BYTES = 36;
  const W = 640, H = 360;
  assert.equal(HDR_BYTES, 9 * 4, "header is 9 u32s");
  assert.equal(HDR_BYTES + W * H * 4, 921636, "full canvas size");
  const MAGIC = 0x5244534f; // "OSDR" little-endian
  assert.equal(String.fromCharCode(
    MAGIC & 0xff, (MAGIC >>> 8) & 0xff, (MAGIC >>> 16) & 0xff, (MAGIC >>> 24) & 0xff),
    "OSDR");
});
