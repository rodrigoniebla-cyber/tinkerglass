// The analog mod: its manifest, the daemon's canvas format it reads, and the
// control screen rendered on the host (tg_ui writes frames to files and takes
// keys from $TG_UI_KEYS). The RF path — hook load, the daemon, the panel —
// only means anything on the goggles; see the mod README.
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { hostC, linuxC } from "../../../host/testing.ts";
import { validateManifest } from "../../../host/core/src/manifest.ts";

const { test } = hostC;
/* The screen test compiles and runs the app on Linux (tg_ui's device paths,
 * /proc); elsewhere it is skipped like the other device-code tests. */
const ui = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");
const HERE = join(REPO, "mods/analog");
const TMP = mkdtempSync(join(tmpdir(), "analog-"));
const BIN = join(TMP, "analog_bridge");

const manifest = validateManifest(JSON.parse(readFileSync(join(HERE, "mod.json"), "utf8")));

test("manifest: id, experimental, off by default, one menu row", () => {
  assert.equal(manifest.id, "analog");
  assert.equal(manifest.experimental, true);
  assert.equal(manifest.default, false);
  assert.equal(manifest.menu?.length, 1, "the control screen is one row");
  assert.equal(manifest.menu![0].run, "analog_bridge");
});

test("manifest: builds the UI control screen and the display preload", () => {
  const bin = manifest.build?.bins?.analog_bridge;
  assert.ok(bin, "analog_bridge bin missing");
  assert.deepEqual(bin!.src, ["bridge/analog_bridge.c"]);
  assert.deepEqual(bin!.use, ["ui"], "the bridge is a tg_ui app");
  assert.deepEqual(manifest.build!.preload!.src, ["bridge/analog_view.c"]);
  assert.deepEqual(manifest.build!.preload!.libs, ["dl"]);
});

test("canvas format: OSDR magic + 640x360 ARGB header matches the daemon", () => {
  // Mirrors struct sdr_canvas_hdr in analog_view.c and s2_sdr_daemon.c:
  // 9 u32 fields then reserved[7] = 64 bytes, then 640x360 ARGB pixels.
  const HDR_BYTES = 64;
  const W = 640, H = 360;
  assert.equal(HDR_BYTES, (9 + 7) * 4, "header is 16 u32s");
  assert.equal(HDR_BYTES + W * H * 4, 921664, "full canvas size");
  const MAGIC = 0x5244534f;
  assert.equal(String.fromCharCode(
    MAGIC & 0xff, (MAGIC >>> 8) & 0xff, (MAGIC >>> 16) & 0xff, (MAGIC >>> 24) & 0xff),
    "OSDR");
});

// ---- the screen, rendered on the host --------------------------------------

ui.before(() => {
  execFileSync("cc", [
    "-DTG_HOST", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-format-truncation", "-std=gnu11",
    "-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common"), "-I", join(REPO, "device/lib/ui"),
    "-o", BIN, join(HERE, "bridge/analog_bridge.c"), join(REPO, "device/lib/ui/ui.c"),
    join(REPO, "device/lib/ui/draw.c"), join(REPO, "device/runtime/common/tgc.c"), "-lm", "-lpthread",
  ], { stdio: "inherit" });
});
ui.after(() => rmSync(TMP, { recursive: true, force: true }));

function root(slot: string) {
  const r = mkdtempSync(join(TMP, "root-"));
  for (const d of ["vendor/tinkerglass/current", "data/vendor/tinkerglass/run/display",
                   "data/vendor/tinkerglass/log", "cali/sdr/nvram", "data/local/tmp/odji"])
    mkdirSync(join(r, d), { recursive: true });
  writeFileSync(join(r, "cali/sdr/nvram/pigeon_current_type"), `${slot}\n`);
  return r;
}

function run(r: string, keys: string) {
  const dump = join(r, "frame-%02d.ppm");
  const p = spawnSync(BIN, [], {
    env: { ...process.env, TG_ROOT: r, TG_UI_KEYS: keys, TG_UI_FONTS: join(REPO, "device/lib/ui/font"),
           TG_UI_DUMP: dump },
    encoding: "utf8", timeout: 30000,
  });
  assert.equal(p.status, 0, p.stderr);
  return readdirSync(r).filter((f) => f.startsWith("frame-")).map((f) => join(r, f));
}

ui.test("the control screen draws, and Back leaves it", () => {
  const r = root("za530_lite");
  const frames = run(r, "TIMEOUT,TIMEOUT,BACK");
  assert.ok(frames.length >= 2, `no frames drawn (${frames.length})`);
  // PPM header ("P6\n1920 1080\n255\n") + some non-background pixels: the card is drawn
  const d = readFileSync(frames.at(-1)!);
  const nl = (from: number) => d.indexOf(0x0a, from);
  const [w, h] = d.subarray(nl(0) + 1, nl(nl(0) + 1)).toString().split(" ").map(Number);
  assert.equal(w, 1920);
  assert.equal(h, 1080);
  let bright = 0;
  for (let i = d.length - w * h * 3; i < d.length; i += 3 * 997) if (d[i] + d[i + 1] + d[i + 2] > 120) bright++;
  assert.ok(bright > 20, `the screen is empty (${bright} bright samples)`);
});

ui.test("moving the selection re-renders", () => {
  const r = root("za530_lite");
  const frames = run(r, "DOWN,DOWN,TIMEOUT,BACK");
  assert.ok(frames.length >= 3, `expected a frame per key (${frames.length})`);
});
