// A whole session against a recorded stream (web/replay.ts instead of USB): what the panel and
// `tg screencast` see of the bridge, and the liveview refusing.
import assert from "node:assert/strict";
import { test } from "node:test";
import { seam, startCast, type CastOptions } from "../web/cast.ts";
import { Health } from "../web/health.ts";
import { accessUnits, replayInterface } from "../web/replay.ts";
import { PIXFMT } from "../web/wire.ts";

const nal = (...b: number[]) => [0, 0, 0, 1, ...b];
const stream = Uint8Array.from([
  ...nal(0x67, 0x64, 0, 0x34, 0xac), ...nal(0x68, 0xee, 0x3c), ...nal(0x65, 0xb8, 1, 2, 3),
  ...nal(0x61, 0x9a, 4), ...nal(0x61, 0x9a, 5),
]);

const control = { launch: async () => ({ pid: 1 }) } as unknown as CastOptions["control"];
const opts = (health: Health, frames: { key: boolean }[] = []): CastOptions => ({
  usb: {} as USBDevice, control, role: 3, client: "test", health, want: { format: "h264" },
  onFrame: (_d, _i, _p, au) => { frames.push({ key: !!au?.key }); },
});
const sleep = (ms: number) => new Promise((ok) => setTimeout(ok, ms));

test("access units of a recording keep SPS/PPS with their IDR slice", () => {
  const au = accessUnits(stream);
  assert.equal(au.length, 3);
  assert.deepEqual([...au[0].subarray(0, 5)], [0, 0, 0, 1, 0x67]);
  assert.equal(au[1][4], 0x61);
});

test("a session starts at the first frame, learns the clock and reports live", async () => {
  seam.video = async () => replayInterface(accessUnits(stream), { fps: 60, deviceOffsetUs: 7_000_000 });
  try {
    const health = new Health(false);
    const frames: { key: boolean }[] = [];
    const cast = await startCast(opts(health, frames));
    await sleep(1300);
    const s = health.snapshot();
    assert.equal(s.state, "live");
    assert.equal(frames[0].key, true);
    assert.ok(frames.length > 20, `${frames.length} frames`);
    assert.ok(Math.abs(health.clock.offsetUs! - 7_000_000) < 20_000, `offset ${health.clock.offsetUs}`);
    assert.ok(s.bridge && s.bridge.sent === 60, "a STAT arrived");
    assert.ok(s.now && s.now.fps > 20);
    await cast.stop("done");
    assert.equal(health.snapshot().state, "ended");
  } finally { delete seam.video; }
});

test("a refusing bridge fails the start with its reason", async () => {
  seam.video = async () => replayInterface(accessUnits(stream), { refuse: "liveview: cannot load libmdcclient.so" });
  try {
    await assert.rejects(startCast(opts(new Health(false))), /the goggles ended the cast: liveview: cannot load libmdcclient\.so/);
    seam.video = async () => replayInterface(accessUnits(stream), { refuse: "the USB video interface is in use by pcdisplay (pid 9): close it first" });
    await assert.rejects(startCast(opts(new Health(false))), /in use by pcdisplay/);
  } finally { delete seam.video; }
});

test("a drone source that announces NV12 and then refuses fails the start", async () => {
  seam.video = async () => replayInterface(accessUnits(stream), { pixfmt: PIXFMT.NV12, refuse: "drone: no video channel" });
  try {
    await assert.rejects(startCast({ ...opts(new Health(false)), want: { format: "nv12" } }), /the goggles ended the cast: drone: no video channel/);
  } finally { delete seam.video; }
});

test("the bridge is not launched when the video interface cannot be claimed", async () => {
  let launched = false;
  seam.video = async () => { throw new Error("video interface is in use"); };
  try {
    const control = { launch: async () => { launched = true; return { pid: 1 }; } } as unknown as CastOptions["control"];
    await assert.rejects(startCast({ ...opts(new Health(false)), control }), /in use/);
    assert.equal(launched, false);
  } finally { delete seam.video; }
});

test("the video interface is released when the launch fails", async () => {
  let closed = false;
  const iface = replayInterface(accessUnits(stream));
  seam.video = async () => ({ ...iface, close: async () => { closed = true; await iface.close(); } });
  try {
    const control = { launch: async () => { throw new Error("no such entry"); }, readWhole: async () => null } as unknown as CastOptions["control"];
    await assert.rejects(startCast({ ...opts(new Health(false)), control }), /no such entry/);
    assert.equal(closed, true);
  } finally { delete seam.video; }
});
