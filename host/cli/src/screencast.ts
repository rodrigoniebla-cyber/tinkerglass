// `tg screencast`: a Screen Cast session (mods/screencast/web/cast.ts) over USB or TCP, its
// frames written to ffplay, stdout, a file or local TCP clients.
import { spawn } from "node:child_process";
import { createWriteStream } from "node:fs";
import { connect, createServer, type Socket } from "node:net";
import { Writable } from "node:stream";
import { finished } from "node:stream/promises";
import { device } from "../../core/src/contract.ts";
import { Role, type Pipe } from "../../core/src/link.ts";
import { discover, DISCOVERY_PORT, type Endpoint } from "./discover.ts";
import { startCast, type Cast } from "../../../mods/screencast/web/cast.ts";
import { Health, healthLine } from "../../../mods/screencast/web/health.ts";
import { DEFAULTS } from "../../../mods/screencast/web/settings.ts";
import { PIXFMT, type Info, type Want } from "../../../mods/screencast/web/wire.ts";

export interface ScreencastOpts {
  want: Want;
  sink: "ffplay" | "stdout" | "file" | "tcp";
  file?: string;
  port?: number;
  host?: string;
  discover?: boolean;
  log: (s: string) => void;
}

const CONNECT_MS = 5000;
/** Received bytes not yet read that pause the socket; it resumes at half. */
const QUEUE_HIGH = 4 << 20;
/** What a sink may hold unwritten before frames are dropped. */
const BACKLOG_BYTES = 8 << 20;
/** A local TCP client this far behind is dropped. */
const CLIENT_BACKLOG_BYTES = 8 << 20;
const HEALTH_EVERY_MS = 5000;

export function parseEndpoint(s: string): Endpoint {
  const m = /^([^:\s]+)(?::(\d+))?$/.exec(s);
  const port = m?.[2] === undefined ? DEFAULTS.port : Number(m[2]);
  if (!m || port < 1 || port > 65535) throw new Error(`--host must be HOST or HOST:PORT (port 1..65535), not "${s}"`);
  return { host: m[1], port };
}

/** A TCP connection as the byte pipe startCast reads and writes. */
export function socketPipe(sock: Socket): Pipe {
  const queue: Uint8Array[] = [];
  let queued = 0;
  let lost: Error | null = null;
  let pending: { ok: (b: Uint8Array) => void; fail: (e: Error) => void } | null = null;
  const lose = (e: Error) => {
    lost ??= e;
    const p = pending;
    pending = null;
    p?.fail(lost);
  };
  sock.on("data", (chunk: Buffer) => {
    const bytes = new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.length);
    if (pending) {
      const p = pending;
      pending = null;
      p.ok(bytes);
      return;
    }
    queue.push(bytes);
    queued += bytes.length;
    if (queued > QUEUE_HIGH) sock.pause();
  });
  sock.on("error", lose);
  sock.on("end", () => lose(new Error("the bridge closed the connection")));
  sock.on("close", () => lose(new Error("connection closed")));
  return {
    async send(data) {
      if (lost || sock.destroyed) throw lost ?? new Error("connection closed");
      if (sock.write(data)) return;
      await new Promise<void>((ok, fail) => {
        const done = () => {
          sock.off("drain", done);
          sock.off("close", done);
          if (lost) fail(lost);
          else ok();
        };
        sock.once("drain", done);
        sock.once("close", done);
      });
    },
    recv() {
      const next = queue.shift();
      if (next) {
        queued -= next.length;
        if (queued <= QUEUE_HIGH / 2 && sock.isPaused()) sock.resume();
        return Promise.resolve(next);
      }
      if (lost) return Promise.reject(lost);
      return new Promise<Uint8Array>((ok, fail) => { pending = { ok, fail }; });
    },
    async close() {
      if (sock.destroyed) return;
      await new Promise<void>((ok) => {
        const t = setTimeout(() => { sock.destroy(); ok(); }, 500);
        sock.end(() => { clearTimeout(t); sock.destroy(); ok(); });
      });
    },
  };
}

function connectBridge(e: Endpoint): Promise<Socket> {
  return new Promise<Socket>((ok, fail) => {
    const sock = connect({ host: e.host, port: e.port });
    const t = setTimeout(() => { sock.destroy(); fail(new Error(`${e.host}:${e.port}: no answer within ${CONNECT_MS / 1000} s`)); }, CONNECT_MS);
    sock.once("error", (err) => { clearTimeout(t); fail(new Error(`${e.host}:${e.port}: ${err.message}`)); });
    sock.once("connect", () => {
      clearTimeout(t);
      sock.removeAllListeners("error");
      sock.setNoDelay(true);
      sock.setKeepAlive(true, 5000);
      ok(sock);
    });
  });
}

/** The bridge over the network: at --host, or the first one that answers discovery. */
async function openBridge(o: ScreencastOpts): Promise<Pipe> {
  const e = o.host ? parseEndpoint(o.host) : await discover(o.log);
  if (!e) throw new Error(`no Screen Cast bridge answered discovery on UDP ${DISCOVERY_PORT} (set the Network mod's mode to ap or join with tg network, start Screen Cast on the goggles, and join the same network)`);
  o.log(`connecting to ${e.host}:${e.port}`);
  return socketPipe(await connectBridge(e));
}

async function goggles(): Promise<USBDevice> {
  let mod: { WebUSB: new (o: { allowAllDevices: boolean }) => USB };
  try { mod = await import("usb"); }    // native (libusb): loaded only when a cast starts
  catch { throw new Error("the 'usb' package is missing (pnpm install; on Linux it needs libusb)"); }
  const dev = (await new mod.WebUSB({ allowAllDevices: true }).getDevices()).find((d) => d.vendorId === device.usb.vid);
  if (!dev) throw new Error("no goggles on USB");
  return dev;
}

/** `close` resolves once what the sink was given has been written out (or it failed or was given up on). */
export interface Sink { stream: Writable; close: () => Promise<void> }

/** Every sink's flush is bounded: a client or player that stopped reading must not hold the exit. */
const FLUSH_MS = 2000;
const bounded = (p: Promise<unknown>) => Promise.race([p.catch(() => {}), new Promise((ok) => setTimeout(ok, FLUSH_MS).unref())]).then(() => {});

/** How ffmpeg reads this stream. */
function input(info: Info): string[] {
  if (info.pixfmt === PIXFMT.NV12) return ["-f", "rawvideo", "-pixel_format", "nv12", "-video_size", `${info.w}x${info.h}`, "-framerate", String(info.fps)];
  return ["-f", "h264", "-framerate", String(info.fps)];
}

function tcpSink(port: number, info: Info, log: (s: string) => void, fail: (why: string) => void): Sink {
  const clients = new Set<Socket>();
  const server = createServer((s) => {
    s.setNoDelay(true);
    clients.add(s);
    s.on("error", () => clients.delete(s));
    s.on("close", () => clients.delete(s));
  });
  server.on("error", (e) => fail(`TCP port ${port}: ${e.message}`));
  server.listen(port, "127.0.0.1", () => log(`listening on 127.0.0.1:${port}; watch with: ffplay ${input(info).join(" ")} tcp://127.0.0.1:${port}`));
  const stream = new Writable({
    write(chunk: Uint8Array, _enc: string, done: () => void) {
      for (const s of clients) {
        if (s.writableLength > CLIENT_BACKLOG_BYTES) { log("dropping a slow TCP client"); s.destroy(); clients.delete(s); }
        else s.write(chunk);
      }
      done();
    },
  });
  return {
    stream,
    close: async () => {
      server.close();
      await bounded(Promise.all([...clients].map((s) => new Promise<void>((ok) => s.end(ok)))));
      for (const s of clients) s.destroy();
    },
  };
}

export function makeSink(o: ScreencastOpts, info: Info, fail: (why: string) => void, stopped: (why: string) => void): Sink {
  switch (o.sink) {
    case "stdout":
      process.stdout.on("error", (e) => fail(`stdout: ${e.message}`));
      return { stream: process.stdout, close: () => bounded(new Promise<void>((ok) => process.stdout.write("", () => ok()))) };
    case "file": {
      const ws = createWriteStream(o.file!);
      ws.on("error", (e) => fail(`${o.file}: ${e.message}`));
      o.log(`writing to ${o.file}; play it with: ffplay ${input(info).join(" ")} ${o.file}`);
      return { stream: ws, close: () => { ws.end(); return bounded(finished(ws)); } };
    }
    case "tcp":
      return tcpSink(o.port ?? 7878, info, o.log, fail);
    case "ffplay": {
      // a live source: no probing delay, no buffering
      const live = info.pixfmt === PIXFMT.H264 ? ["-fflags", "nobuffer", "-flags", "low_delay", "-probesize", "32768"] : [];
      const child = spawn("ffplay", ["-loglevel", "warning", ...live, ...input(info), "-i", "-", "-window_title", `goggles ${info.w}x${info.h}`],
        { stdio: ["pipe", "inherit", "inherit"] });
      const exited = new Promise<void>((ok) => {
        child.on("error", (e) => { fail(`ffplay: ${e.message} (install ffmpeg, or use --out)`); ok(); });
        child.on("exit", () => { stopped("ffplay closed"); ok(); });
      });
      child.stdin.on("error", () => {});
      return { stream: child.stdin, close: () => { child.kill("SIGTERM"); return bounded(exited); } };
    }
  }
}

/** Casts until the session ends; resolves with why it ended. */
export async function screencast(o: ScreencastOpts): Promise<string> {
  const networked = !!o.host || !!o.discover;
  const usb = networked ? undefined : await goggles();
  const pipe = networked ? await openBridge(o) : undefined;
  const health = new Health(false);
  const out: { sink?: Sink } = {};       // made at the first frame, when its format is known
  let cast: Cast | undefined;
  let failure = "";
  const fail = (why: string) => { failure ||= why; void cast?.stop(failure); };
  const stopped = (why: string) => void cast?.stop(why);
  // a sink this far behind drops frames (an H.264 stream resumes at a key frame) instead of buffering without bound
  let dropping = false;
  try {
    cast = await startCast({
      usb, pipe, role: Role.CLI, client: "tg screencast", want: o.want, onLog: o.log, health,
      onFrame: (data, info, _pts, au) => {
        const s = (out.sink ??= makeSink(o, info, fail, stopped)).stream;
        if (dropping && s.writableLength <= BACKLOG_BYTES / 2 && (!au || au.key)) dropping = false;
        if (!dropping && s.writableLength > BACKLOG_BYTES) { dropping = true; o.log("the sink is too slow: dropping frames"); }
        if (!dropping) s.write(data);
      },
    });
  } catch (e) {
    await usb?.close().catch(() => {});
    await pipe?.close().catch(() => {});
    throw e;
  }
  const running = cast;
  if (failure) void running.stop(failure);
  const { info } = running;
  o.log(info.pixfmt === PIXFMT.NV12 ? `casting the drone's picture, NV12 ${info.w}x${info.h} at up to ${info.fps} fps`
    : `casting the liveview stream, H.264 ${info.w}x${info.h}`);
  // with --stdout the frames own stdout and the health lines would only add noise on stderr
  const report = o.sink === "stdout" ? undefined : setInterval(() => o.log(healthLine(health.snapshot())), HEALTH_EVERY_MS);
  const interrupt = () => void running.stop("stopped here");
  process.once("SIGINT", interrupt);
  process.once("SIGTERM", interrupt);
  const why = await running.ended;
  clearInterval(report);
  process.off("SIGINT", interrupt);
  process.off("SIGTERM", interrupt);
  await out.sink?.close();
  await usb?.close().catch(() => {});
  // a sink that broke (ffplay missing, disk full, port taken) is a failed cast; Ctrl-C and a closed player are not
  if (failure) throw new Error(failure);
  return why;
}
