// `tg screencast` — connect to the goggles over USB, launch the Screen Cast
// bridge, and stream its BGRA frames to stdout (for `ffplay`) or to a file.
// The device-side bridge is mods/screencast/bridge; the wire format lives in
// mods/screencast/bridge/bridge.h.
//
// This file keeps the protocol self-contained. The Mac / PC gets the frames
// via WebUSB (the `usb` package), same transport pcdisplay uses in reverse.
import { spawn, type ChildProcess } from "node:child_process";
import { createWriteStream, type WriteStream } from "node:fs";
import { createServer, type Server, type Socket } from "node:net";
import { Writable } from "node:stream";
import { device } from "../../core/src/contract.ts";
import { sleep } from "../../core/src/device.ts";
import { launchApp } from "../../core/src/apps.ts";
import { openInterface, type UsbInterface } from "../../core/src/link.ts";
import { connectDevice } from "./adb.ts";

const VIDEO_PROTOCOL = device.usb.protocols.video;       // 3
const MAX_RECORD = 16 << 20;                             // match SCREENCAST_MAX_RECORD
const DEFAULT_SCALE = 2;
const DEFAULT_FPS = 15;
// First record every session is INFO with body_len=24, so the length prefix is
// 4(tag) + 24(body) = 28 = 0x0000001C, followed by the "INFO" tag. Scan for
// this magic on connect to skip stale bytes left in the FunctionFS IN endpoint
// buffer from a previous session (clears a USB wedge without power-cycling).
const INFO_MAGIC = new Uint8Array([0x00, 0x00, 0x00, 0x1c, 0x49, 0x4e, 0x46, 0x4f]);
// Sanity bounds for the INFO we land on; if width/height are implausible the
// magic was a coincidence inside stale JPEG bytes, keep scanning.
const MIN_DIM = 1;
const MAX_DIM = 7680;

function indexOfSubarray(hay: Uint8Array, needle: Uint8Array): number {
  const h = hay.length, n = needle.length;
  if (n === 0 || h < n) return -1;
  outer: for (let i = 0; i + n <= h; i++) {
    for (let j = 0; j < n; j++) if (hay[i + j] !== needle[j]) continue outer;
    return i;
  }
  return -1;
}

export interface ScreencastOpts {
  scale?: 1 | 2 | 4;
  fps?: number;
  pixfmt?: "mjpeg" | "bgra" | "h264";
  quality?: number;
  /** Where frames go. Default: ffplay window (interactive) or stdout (piped).
   * "tcp": listen on `port` (default 7878) and fan frames out to every
   * connected client — the "Native Video Output" mode. */
  sink?: "ffplay" | "stdout" | "file" | "tcp";
  file?: string;
  /** TCP server port when `sink === "tcp"`. */
  port?: number;
  /** adb serial, if more than one device is attached. */
  serial?: string;
  /** stderr log line per update. */
  log: (s: string) => void;
}

interface UsbModule {
  WebUSB: new (o: { allowAllDevices: boolean }) => USB;
}

function be32(bytes: Uint8Array, off: number): number {
  return ((bytes[off] << 24) | (bytes[off + 1] << 16) | (bytes[off + 2] << 8) | bytes[off + 3]) >>> 0;
}
function putBe32(dst: Uint8Array, off: number, v: number): void {
  dst[off] = (v >>> 24) & 0xff; dst[off + 1] = (v >>> 16) & 0xff;
  dst[off + 2] = (v >>> 8) & 0xff; dst[off + 3] = v & 0xff;
}

async function pickDevice(): Promise<USBDevice> {
  let usbMod: UsbModule;
  try { usbMod = (await import("usb")) as unknown as UsbModule; }
  catch { throw new Error("the 'usb' package is not installed (pnpm install; it needs libusb on Linux)"); }
  const usb = new usbMod.WebUSB({ allowAllDevices: true });
  const devs = await usb.getDevices();
  const dev = devs.find((x) => x.vendorId === device.usb.vid);
  if (!dev) throw new Error("no DJI device on USB; put the goggles in the tinkerglass USB mode (start a session)");
  return dev;
}

/** Pump: pulls records from the pipe. Returns on EOF or Quit. */
async function readLoop(pipe: UsbInterface, onInfo: (w: number, h: number, fps: number, pixfmt: number) => void,
                        onFrame: (buf: Uint8Array) => void, log: (s: string) => void): Promise<void> {
  let carry = new Uint8Array(0);
  let synced = false;
  let skipped = 0;
  while (true) {
    let chunk: Uint8Array;
    try { chunk = await pipe.recv(); }
    catch (e) { log(`usb read ended: ${(e as Error).message}`); return; }
    if (!chunk.length) continue;

    // Merge carry + chunk; cheap grow-as-we-go.
    const merged = new Uint8Array(carry.length + chunk.length);
    merged.set(carry, 0); merged.set(chunk, carry.length);
    carry = merged;

    // Sync phase: FunctionFS bulk IN buffers can hold stale bytes from a
    // previous session (power-cycle clears them per AGENTS.md). Rather than
    // require the user to pull power, scan for the INFO magic that opens
    // every valid session and discard anything before it.
    while (!synced) {
      const i = indexOfSubarray(carry, INFO_MAGIC);
      if (i < 0) {
        // keep enough tail to catch a magic split across chunks
        const keep = Math.min(carry.length, INFO_MAGIC.length - 1);
        skipped += carry.length - keep;
        carry = carry.subarray(carry.length - keep);
        break;
      }
      // Validate the INFO body: 24 bytes of (w,h,fpsN,fpsD,pixfmt,proto).
      if (carry.length < i + 4 + 28) { // need full INFO (prefix+tag+body)
        if (i > 0) { skipped += i; carry = carry.subarray(i); }
        break;
      }
      const w = be32(carry, i + 8), h = be32(carry, i + 12);
      if (w < MIN_DIM || w > MAX_DIM || h < MIN_DIM || h > MAX_DIM) {
        // false-positive magic inside stale JPEG bytes; keep scanning after it
        skipped += i + INFO_MAGIC.length;
        carry = carry.subarray(i + INFO_MAGIC.length);
        continue;
      }
      if (i > 0 || skipped > 0) {
        skipped += i;
        log(`sync: skipped ${skipped} stale bytes before INFO`);
      }
      carry = carry.subarray(i);
      synced = true;
    }
    if (!synced) continue;

    for (;;) {
      if (carry.length < 4) break;
      const n = be32(carry, 0);
      if (n < 4 || n > MAX_RECORD) throw new Error(`bogus record length ${n}`);
      if (carry.length < 4 + n) break;
      const body = carry.subarray(4, 4 + n);
      const tag = String.fromCharCode(body[0], body[1], body[2], body[3]);
      const payload = body.subarray(4);
      switch (tag) {
        case "INFO": {
          if (payload.length < 24) throw new Error("INFO too short");
          const w = be32(payload, 0), h = be32(payload, 4);
          const fpsNum = be32(payload, 8), fpsDen = be32(payload, 12) || 1;
          const pixfmt = be32(payload, 16);
          onInfo(w, h, Math.round(fpsNum / fpsDen), pixfmt);
          break;
        }
        case "FRAM": {
          if (payload.length < 12) throw new Error("FRAM too short");
          onFrame(payload.subarray(12));
          break;
        }
        case "PONG": break;                    // reserved for latency measurement
        case "DONE": {
          const reason = new TextDecoder().decode(payload);
          log(`bridge DONE: ${reason}`);
          return;
        }
        default:
          log(`unknown record ${tag}; skipping`);
      }
      carry = carry.subarray(4 + n);
    }
  }
}

async function sendRecord(pipe: UsbInterface, tag: string, body: Uint8Array): Promise<void> {
  const payload = 4 + body.length;
  const buf = new Uint8Array(4 + payload);
  putBe32(buf, 0, payload);
  buf[4] = tag.charCodeAt(0); buf[5] = tag.charCodeAt(1); buf[6] = tag.charCodeAt(2); buf[7] = tag.charCodeAt(3);
  buf.set(body, 8);
  await pipe.send(buf);
}

const PIXFMT_BGRA = 1;
const PIXFMT_H264 = 2;
const PIXFMT_MJPEG = 3;
/* H.264 flavors the drone-video mods announce. Framing is the same as
 * PIXFMT_H264 — Annex-B NAL units — so the sink paths reuse the H.264
 * branch; only the label changes so logs and ffplay window titles tell
 * screencast's own H.264 apart from a drone capture. */
const PIXFMT_H264_LIVEVIEW = 4;   // mods/dronecast
const PIXFMT_H264_WL = 5;         // mods/wlvdectap

const isH264 = (p: number) =>
  p === PIXFMT_H264 || p === PIXFMT_H264_LIVEVIEW || p === PIXFMT_H264_WL;
const pixfmtLabel = (p: number) =>
  p === PIXFMT_H264_LIVEVIEW ? "H264/liveview" :
  p === PIXFMT_H264_WL       ? "H264/wl" :
  p === PIXFMT_H264          ? "H264" :
  p === PIXFMT_MJPEG         ? "MJPEG" : "BGRA";

/** TCP server sink: listen on `opts.port` (default 7878) and fan each frame
 *  out to every connected client. Slow clients are dropped (per-socket queue
 *  budget) so one stuck reader can't stall the whole stream. */
function makeTcpSink(
  opts: ScreencastOpts,
  w: number,
  h: number,
  fps: number,
  pixfmt: number,
  pfLabel: string,
): { stream: Writable; cleanup: () => void } {
  const port = opts.port ?? 7878;
  const clients = new Set<Socket>();
  const SLOW_LIMIT = 8 << 20; // 8 MiB per-client backlog budget
  const server: Server = createServer((sock) => {
    sock.setNoDelay(true);
    clients.add(sock);
    opts.log(`tcp: client connected from ${sock.remoteAddress}:${sock.remotePort} (${clients.size} total)`);
    const drop = () => { clients.delete(sock); try { sock.destroy(); } catch {} };
    sock.on("error", drop);
    sock.on("close", () => {
      clients.delete(sock);
      opts.log(`tcp: client gone (${clients.size} total)`);
    });
  });
  server.listen(port, "127.0.0.1", () => {
    opts.log(`tcp: listening on 127.0.0.1:${port} — ${pfLabel} ${w}x${h}@${fps}; `
      + (pixfmt === PIXFMT_MJPEG
        ? `decode with: ffplay -f mjpeg -framerate ${fps} tcp://127.0.0.1:${port}`
        : isH264(pixfmt)
        ? `decode with: ffplay -f h264 -framerate ${fps} tcp://127.0.0.1:${port}`
        : `decode with: ffplay -f rawvideo -pixel_format bgra -video_size ${w}x${h} -framerate ${fps} tcp://127.0.0.1:${port}`));
  });
  const stream = new Writable({
    write(chunk, _enc, cb) {
      for (const sock of clients) {
        if (sock.writableLength > SLOW_LIMIT) {
          opts.log(`tcp: dropping slow client ${sock.remoteAddress}:${sock.remotePort} (${sock.writableLength} B queued)`);
          clients.delete(sock);
          try { sock.destroy(); } catch {}
          continue;
        }
        try { sock.write(chunk); } catch { /* client drop handled by its own listeners */ }
      }
      cb();
    },
  });
  return {
    stream,
    cleanup: () => {
      for (const sock of clients) try { sock.destroy(); } catch {}
      clients.clear();
      try { server.close(); } catch {}
    },
  };
}

/** Pick the frame destination. ffplay is spawned once we know W/H. */
function makeSink(opts: ScreencastOpts, w: number, h: number, fps: number, pixfmt: number): { stream: Writable; cleanup: () => void } {
  const sink = opts.sink ?? (process.stdout.isTTY ? "ffplay" : "stdout");
  const pfLabel = pixfmtLabel(pixfmt);
  if (sink === "stdout") {
    if (pixfmt === PIXFMT_MJPEG) {
      opts.log(`writing MJPEG (concatenated JPEG frames) to stdout — decode with: ffplay -f mjpeg -framerate ${fps} -`);
    } else if (isH264(pixfmt)) {
      opts.log(`writing raw H264 Annex-B (${pfLabel}) to stdout — decode with: ffplay -f h264 -framerate ${fps} -`);
    } else {
      opts.log(`writing raw BGRA to stdout — decode with: ffplay -f rawvideo -pixel_format bgra -video_size ${w}x${h} -framerate ${fps} -`);
    }
    return { stream: process.stdout, cleanup: () => {} };
  }
  if (sink === "file") {
    if (!opts.file) throw new Error("--out needs a file path");
    const ws = createWriteStream(opts.file);
    opts.log(`writing ${pfLabel} to ${opts.file} (${w}x${h}@${fps}, pixfmt ${pfLabel})`);
    return { stream: ws, cleanup: () => ws.end() };
  }
  if (sink === "tcp") {
    return makeTcpSink(opts, w, h, fps, pixfmt, pfLabel);
  }
  // ffplay
  const args = pixfmt === PIXFMT_MJPEG
    ? [
        "-loglevel", "warning",
        "-f", "mjpeg",
        "-framerate", String(fps),
        "-i", "-",
        "-window_title", `tinkerglass screencast ${w}x${h}@${fps} MJPEG`,
      ]
    : isH264(pixfmt)
    ? [
        "-loglevel", "warning",
        "-f", "h264",
        "-framerate", String(fps),
        "-i", "-",
        "-window_title", `tinkerglass screencast ${w}x${h}@${fps} ${pfLabel}`,
      ]
    : [
        "-loglevel", "warning",
        "-f", "rawvideo",
        "-pixel_format", "bgra",
        "-video_size", `${w}x${h}`,
        "-framerate", String(fps),
        "-i", "-",
        "-window_title", `tinkerglass screencast ${w}x${h}@${fps} BGRA`,
      ];
  let child: ChildProcess;
  try { child = spawn("ffplay", args, { stdio: ["pipe", "inherit", "inherit"] }); }
  catch (e) { throw new Error(`ffplay not found: ${(e as Error).message}. Install ffmpeg or run: tg screencast --out frames.raw`); }
  child.on("error", (e) => opts.log(`ffplay: ${(e as Error).message} (install ffmpeg, or run with --out)`));
  child.on("exit", (code) => opts.log(`ffplay exited (${code})`));
  return { stream: child.stdin as WriteStream, cleanup: () => { try { child.kill("SIGTERM"); } catch { /* */ } } };
}

/** Run the screencast session until the device bridge ends or the user Ctrl-C's. */
export async function screencast(opts: ScreencastOpts): Promise<void> {
  // Launch over ADB — same pattern as `tg dev open`. tinkerglass USB mode leaves
  // ADB up on interface 8 (docs/architecture.md), so this works alongside WebUSB
  // on the video interface.
  opts.log("launching screencast_bridge on the goggles...");
  const adbDev = await connectDevice(opts.serial);
  const args: string[] = [];
  if (opts.scale) args.push(`--scale=${opts.scale}`);
  if (opts.fps) args.push(`--fps=${opts.fps}`);
  if (opts.pixfmt) args.push(`--pixfmt=${opts.pixfmt}`);
  if (opts.quality) args.push(`--quality=${opts.quality}`);
  await launchApp(adbDev, "screencast", args).catch((e) => {
    throw new Error(`could not launch screencast on the goggles (is a session running?): ${(e as Error).message}`);
  });

  // Give the bridge a beat to open the video endpoints before we grab them.
  await sleep(300);

  const dev = await pickDevice();
  if (!dev.opened) await dev.open();

  // Open the video interface (same one pcdisplay uses, but the direction is reversed).
  let pipe: UsbInterface;
  try { pipe = await openInterface(dev, VIDEO_PROTOCOL, "video interface"); }
  catch (e) { throw new Error(`cannot claim the video interface: ${(e as Error).message}`); }

  // Say hello; the bridge replies with INFO, then starts sending FRAM records.
  // want_pixfmt is advisory — the bridge's --pixfmt flag (from launchApp above)
  // is what actually chooses the format today; bridges on protocol v2+ may
  // honour this to negotiate without a relaunch.
  const hello = new Uint8Array(8);
  putBe32(hello, 0, 2);             // protocol version (v2 = MJPEG added)
  putBe32(hello, 4, opts.pixfmt === "mjpeg" ? PIXFMT_MJPEG : opts.pixfmt === "h264" ? PIXFMT_H264 : PIXFMT_BGRA);
  await sendRecord(pipe, "HELO", hello);

  interface Sink { stream: Writable; cleanup: () => void }
  let sink: Sink | null = null;
  const setSink = (s: Sink) => { sink = s; };
  let frameBytes = 0;
  let frames = 0;
  let lastReport = Date.now();

  const stop = async () => {
    try { await sendRecord(pipe, "QUIT", new Uint8Array(0)); } catch { /* */ }
    try { await pipe.close(); } catch { /* */ }
    sink?.cleanup();
  };
  process.on("SIGINT", () => { opts.log("stopping..."); stop().finally(() => process.exit(0)); });
  process.on("SIGTERM", () => { stop().finally(() => process.exit(0)); });

  await readLoop(pipe,
    (w, h, fps, pixfmt) => {
      const pfLabel = pixfmt === PIXFMT_H264 ? "H264" : pixfmt === PIXFMT_MJPEG ? "MJPEG" : "BGRA";
      opts.log(`bridge INFO: ${w}x${h}@${fps} ${pfLabel}`);
      setSink(makeSink(opts, w, h, fps, pixfmt));
    },
    (bytes) => {
      if (!sink) return;
      sink.stream.write(bytes);
      frames++;
      frameBytes += bytes.length;
      const now = Date.now();
      if (now - lastReport > 2000) {
        const mb = (frameBytes / 1e6).toFixed(1);
        const r = (frames * 1000 / (now - lastReport)).toFixed(1);
        opts.log(`cast: ${frames} frames, ${mb} MB in last window (${r} fps)`);
        frames = 0; frameBytes = 0; lastReport = now;
      }
    },
    opts.log,
  );

  (sink as Sink | null)?.cleanup();
  await pipe.close().catch(() => {});
}
