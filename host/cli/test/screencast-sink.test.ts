// What `tg screencast` does with its output when the session ends: nothing is left unwritten,
// and a sink that broke is reported.
import assert from "node:assert/strict";
import { mkdtempSync, readFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { makeSink, type ScreencastOpts } from "../src/screencast.ts";
import { PIXFMT, type Info } from "../../../mods/screencast/web/wire.ts";

const info = { w: 1920, h: 1080, fps: 30, pixfmt: PIXFMT.H264 } as Info;

test("closing a file sink waits until everything is on disk", async () => {
  const file = join(mkdtempSync(join(tmpdir(), "tg-sink-")), "out.h264");
  const o: ScreencastOpts = { want: { format: "h264" }, sink: "file", file, log: () => {} };
  const sink = makeSink(o, info, () => assert.fail("no failure expected"), () => {});
  const chunk = Buffer.alloc(1 << 20, 7);
  for (let i = 0; i < 8; i++) sink.stream.write(chunk);
  await sink.close();
  assert.equal(readFileSync(file).length, 8 << 20);
});

test("a file that cannot be created is a failure", async () => {
  const fails: string[] = [];
  const o: ScreencastOpts = { want: { format: "h264" }, sink: "file", file: "/nonexistent-dir/out.h264", log: () => {} };
  const sink = makeSink(o, info, (w) => fails.push(w), () => {});
  await sink.close();
  assert.equal(fails.length, 1);
  assert.match(fails[0], /nonexistent-dir/);
});

test("a missing ffplay is a failure, not a normal stop", async () => {
  const fails: string[] = [], stops: string[] = [];
  const path = process.env.PATH;
  process.env.PATH = "/nonexistent";
  try {
    const sink = makeSink({ want: { format: "h264" }, sink: "ffplay", log: () => {} }, info, (w) => fails.push(w), (w) => stops.push(w));
    await sink.close();
  } finally { process.env.PATH = path; }
  assert.equal(fails.length, 1);
  assert.match(fails[0], /ffplay/);
  assert.deepEqual(stops, []);
});
