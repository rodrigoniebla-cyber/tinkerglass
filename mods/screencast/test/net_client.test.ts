import assert from "node:assert/strict";
import { test } from "node:test";
import type { Pipe } from "../../../host/core/src/link.ts";
import { broadcastAddresses, parseReply, sweepAddresses } from "../../../host/cli/src/discover.ts";
import { parseEndpoint } from "../../../host/cli/src/screencast.ts";
import { startCast, type CastOptions } from "../web/cast.ts";
import { Health } from "../web/health.ts";
import { PIXFMT, VERSION } from "../web/wire.ts";

const nal = (...b: number[]) => [0, 0, 0, 1, ...b];
const keyUnit = Uint8Array.from([...nal(0x67, 0x64, 0, 0x34, 0xac), ...nal(0x68, 0xee, 0x3c), ...nal(0x65, 0xb8, 1, 2, 3)]);
const deltaUnit = Uint8Array.from(nal(0x61, 0x9a, 4));

const be32 = (...v: number[]) => { const b = new Uint8Array(4 * v.length); v.forEach((x, i) => new DataView(b.buffer).setUint32(4 * i, x)); return b; };
const be64 = (v: number) => { const b = new Uint8Array(8); new DataView(b.buffer).setBigUint64(0, BigInt(v)); return b; };
function record(tag: string, ...body: Uint8Array[]): Uint8Array {
  const n = body.reduce((a, b) => a + b.length, 0);
  const out = new Uint8Array(8 + n);
  new DataView(out.buffer).setUint32(0, 4 + n);
  for (let i = 0; i < 4; i++) out[4 + i] = tag.charCodeAt(i);
  let at = 8;
  for (const b of body) { out.set(b, at); at += b.length; }
  return out;
}

interface FakeBridge extends Pipe { sent: string[]; closed: boolean; fail: (e: Error) => void }

function fakeBridge(reply: (nonce: number) => Uint8Array[], chunk: number): FakeBridge {
  const queue: Uint8Array[] = [];
  let wake: (() => void) | null = null;
  let failure: Error | null = null;
  const push = (bytes: Uint8Array) => {
    for (let at = 0; at < bytes.length; at += chunk) queue.push(bytes.subarray(at, at + chunk));
    wake?.();
    wake = null;
  };
  const pipe: FakeBridge = {
    sent: [],
    closed: false,
    fail(e) { failure = e; wake?.(); wake = null; },
    async send(data) {
      const tag = String.fromCharCode(...data.subarray(4, 8));
      pipe.sent.push(tag);
      if (tag === "HELO") for (const r of reply(new DataView(data.buffer, data.byteOffset, data.byteLength).getUint32(12))) push(r);
    },
    async recv() {
      while (!queue.length) {
        if (failure) throw failure;
        if (pipe.closed) throw new Error("closed");
        await new Promise<void>((ok) => { wake = ok; });
      }
      return queue.shift()!;
    },
    async close() { pipe.closed = true; wake?.(); wake = null; },
  };
  return pipe;
}

const info = (nonce: number) => record("INFO", be32(VERSION, nonce, 1920, 1080, 30, PIXFMT.H264));
const fram = (seq: number, au: Uint8Array) => record("FRAM", be64(1_000_000 + seq * 33_000), be32(seq), au);

interface Frame { key: boolean; size: number }

function options(pipe: Pipe, frames: Frame[], want = 0): CastOptions & { enough: Promise<void> } {
  let resolve!: () => void;
  const enough = new Promise<void>((ok) => { resolve = ok; });
  if (want === 0) resolve();
  return {
    pipe, role: 3, client: "test", health: new Health(false), want: { format: "h264" }, enough,
    control: { launch: async () => { throw new Error("a pipe session must not launch the bridge"); } } as unknown as CastOptions["control"],
    onFrame: (d, _i, _p, au) => { frames.push({ key: !!au?.key, size: d.length }); if (frames.length >= want) resolve(); },
  };
}

test("a pipe session reassembles INFO and FRAM records from small chunks and stops with QUIT", async () => {
  const pipe = fakeBridge((nonce) => [info(nonce), fram(0, keyUnit), fram(1, deltaUnit), fram(2, deltaUnit)], 5);
  const frames: Frame[] = [];
  const o = options(pipe, frames, 3);
  const cast = await startCast(o);
  assert.deepEqual({ w: cast.info.w, h: cast.info.h, fps: cast.info.fps, pixfmt: cast.info.pixfmt }, { w: 1920, h: 1080, fps: 30, pixfmt: PIXFMT.H264 });
  await o.enough;
  assert.deepEqual(frames, [{ key: true, size: keyUnit.length }, { key: false, size: deltaUnit.length }, { key: false, size: deltaUnit.length }]);
  assert.ok(pipe.sent.includes("HELO"));
  await cast.stop("done");
  assert.equal(await cast.ended, "done");
  assert.equal(pipe.sent.at(-1), "QUIT");
  assert.ok(pipe.closed);
  assert.equal(o.health.snapshot().state, "ended");
});

test("a connection that dies ends the session as a network failure", async () => {
  const pipe = fakeBridge((nonce) => [info(nonce), fram(0, keyUnit)], 64);
  const cast = await startCast(options(pipe, []));
  pipe.fail(new Error("connection reset"));
  assert.equal(await cast.ended, "network: connection reset");
});

test("a bridge refusing in network mode fails the start with its reason", async () => {
  const pipe = fakeBridge((nonce) => [info(nonce), record("DONE", new TextEncoder().encode("NV12 over the network needs --scale=4"))], 16);
  await assert.rejects(startCast(options(pipe, [])), /NV12 over the network needs --scale=4/);
  assert.ok(pipe.closed);
});

test("startCast needs a USB device or a pipe", async () => {
  await assert.rejects(startCast({ ...options(fakeBridge(() => [], 8), []), pipe: undefined }), /USB device or a pipe/);
});

test("--host takes HOST or HOST:PORT", () => {
  assert.deepEqual(parseEndpoint("192.168.4.1"), { host: "192.168.4.1", port: 47800 });
  assert.deepEqual(parseEndpoint("goggles.lan:5000"), { host: "goggles.lan", port: 5000 });
  assert.throws(() => parseEndpoint("host:0"), /--host/);
  assert.throws(() => parseEndpoint("host:70000"), /--host/);
  assert.throws(() => parseEndpoint(""), /--host/);
});

test("a discovery reply is exactly TGD! IPV4 PORT and a newline", () => {
  const enc = (s: string) => new TextEncoder().encode(s);
  assert.deepEqual(parseReply(enc("TGD! 192.168.4.1 47800\n")), { host: "192.168.4.1", port: 47800 });
  for (const bad of ["TGD! 192.168.4.1 47800", "TGD? 192.168.4.1 47800\n", "TGD! 999.1.1.1 47800\n", "TGD! 1.2.3.4 0\n", "TGD! 1.2.3.4 65536\n", "TGD! host 80\n"])
    assert.equal(parseReply(enc(bad)), null, bad);
});

test("discovery targets each external IPv4 interface's directed broadcast", () => {
  const nic = (address: string, netmask: string, internal = false) => ({ address, netmask, family: "IPv4" as const, mac: "", internal, cidr: null });
  const got = broadcastAddresses({
    lo: [nic("127.0.0.1", "255.0.0.0", true)],
    eth0: [nic("192.168.1.20", "255.255.255.0"), { ...nic("fe80::1", "ffff::"), family: "IPv6" as never }],
    wlan0: [nic("10.1.2.3", "255.255.0.0")],
    odd: [nic("172.16.5.9", "255.255.255.252")],
  });
  assert.deepEqual(got.sort(), ["10.1.255.255", "172.16.5.11", "192.168.1.255"]);
});

test("the sweep asks every other host of networks up to /22, nearest first", () => {
  const nic = (address: string, netmask: string, internal = false) => ({ address, netmask, family: "IPv4" as const, mac: "", internal, cidr: null });
  const small = sweepAddresses({ eth0: [nic("192.168.1.2", "255.255.255.248")], lo: [nic("127.0.0.1", "255.0.0.0", true)] });
  assert.deepEqual(small, ["192.168.1.3", "192.168.1.1", "192.168.1.4", "192.168.1.5", "192.168.1.6"]);
  const lan = sweepAddresses({ eth0: [nic("192.168.68.62", "255.255.252.0")] });
  assert.equal(lan.length, 1021);
  assert.deepEqual(lan.slice(0, 2), ["192.168.68.63", "192.168.68.61"]);
  assert.ok(lan.includes("192.168.71.254") && lan.includes("192.168.68.1") && !lan.includes("192.168.71.255") && !lan.includes("192.168.68.0"));
  assert.deepEqual(sweepAddresses({ wlan0: [nic("10.1.2.3", "255.255.248.0")], p2p: [nic("10.9.9.9", "255.255.255.255")] }), []);
});
