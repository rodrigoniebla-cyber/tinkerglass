// The no_poweroff mod: smoke-test the manifest. The runtime wake-lock itself
// only means anything on the goggles (see the hardware test plan in the mod's
// README); this test keeps the schema from drifting.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { hostC } from "../../../host/testing.ts";
import { validateManifest } from "../../../host/core/src/manifest.ts";

const { test } = hostC;

const HERE = dirname(fileURLToPath(import.meta.url));
const manifest = validateManifest(JSON.parse(readFileSync(resolve(HERE, "../mod.json"), "utf8")));

test("manifest: id, firmware, experimental, default", () => {
  assert.equal(manifest.id, "no_poweroff");
  assert.deepEqual(manifest.firmware, ["01.00.1600"]);
  assert.equal(manifest.experimental, true);
  assert.equal(manifest.default, false);
});

test("manifest: enabled setting is bool, default off", () => {
  const cfg = manifest.config?.enabled;
  assert.ok(cfg, "enabled setting missing");
  assert.equal(cfg.type, "bool");
  assert.equal(cfg.default, false);
});

test("manifest: builds a preload lib from no_poweroff.c", () => {
  assert.ok(manifest.build?.preload, "no preload build unit");
  assert.deepEqual(manifest.build!.preload!.src, ["no_poweroff.c"]);
});
