// One Screen Cast session, shared by the panel and `tg screencast`: start the bridge through the
// control link and read the USB video interface, or talk to a bridge over a network pipe.
import { devPath } from "#core/contract.ts";
import { connectControl, openInterface, Role, USB_PROTOCOL, type ControlLink, type Pipe, type UsbInterface } from "#core/link.ts";
import { accessUnit, type AccessUnit } from "./h264.ts";
import type { Health } from "./health.ts";
import { hello, newNonce, PIXFMT, ping, quit, Reader, type Info, type Want } from "./wire.ts";

export interface CastOptions {
  /** over USB: the goggles (the bridge is started through the control link) */
  usb?: USBDevice;
  /** over the network: a connection to a running bridge */
  pipe?: Pipe;
  /** the control link to use; without one a link is opened for the start and closed again */
  control?: ControlLink | null;
  role: Role;
  client: string;
  want: Want;
  health: Health;
  onFrame: (data: Uint8Array, info: Info, ptsUs: number, au: AccessUnit | null) => void;
  onLog?: (line: string) => void;
}

export interface Cast {
  info: Info;
  /** resolves with why the session ended */
  ended: Promise<string>;
  stop: (why?: string) => Promise<void>;
}

/** The bridge answers HELO with INFO within this long; NV12 longer, its INFO waits for the first decoded frame. */
const INFO_MS = 5000;
const NV12_INFO_MS = 12000;
/** A liveview source that gives no frame within this long is taken as unavailable. */
const FIRST_FRAME_MS = 4000;
/** Stopping waits this long for QUIT to go out, and again for the interface to close. */
const STOP_WAIT_MS = 1000;
const PING_MS = 1000;
const LAUNCH_READY_MS = 10000;

/** Replaces the USB video interface: the demo page and the host tests play a recorded stream. */
export const seam: { video?: () => Promise<UsbInterface> } = {};

const LOG = devPath("run", "screencast/bridge.log");

/** Start the bridge for USB; a refusal carries the last line of its log (it says why). */
async function launch(control: ControlLink): Promise<number> {
  try {
    return (await control.launch({ entry: "screencast", args: ["usb"], replace: true, readyTimeoutMs: LAUNCH_READY_MS })).pid;
  } catch (e) {
    const log = await control.readWhole(LOG).catch(() => null);
    const last = log ? new TextDecoder().decode(log).trim().split("\n").pop()?.replace(/^\d+ /, "") : undefined;
    throw new Error(last ? `${(e as Error).message}: ${last}` : (e as Error).message);
  }
}

/** The video pipe over USB. The interface is claimed before the launch: a launch replaces a running bridge,
 * which must not happen when this claim would be refused. */
async function usbVideo(usb: USBDevice, o: CastOptions): Promise<Pipe> {
  const video = await (seam.video ?? (() => openInterface(usb, USB_PROTOCOL.video, "video interface")))();
  try {
    const control = o.control ?? await connectControl(usb, 0, o.role, o.client);
    try {
      const pid = await launch(control);      // not inside onLog's arguments: `?.` skips them when there is no onLog
      o.onLog?.(`bridge started (pid ${pid})`);
    } finally {
      if (!o.control) await control.close();
    }
  } catch (e) {
    await video.close().catch(() => {});
    throw e;
  }
  return video;
}

interface Deadline { expired: Promise<string>; cancel: () => void }

/** Resolves with `why` after `ms`, unless cancelled. */
function deadline(ms: number, why: string): Deadline {
  let t: ReturnType<typeof setTimeout>;
  const expired = new Promise<string>((ok) => { t = setTimeout(() => ok(why), ms); });
  return { expired, cancel: () => clearTimeout(t) };
}

/** A promise and the function that resolves it. */
function signal<T>() {
  let resolve!: (v: T) => void;
  const promise = new Promise<T>((ok) => { resolve = ok; });
  return { promise, resolve };
}

export async function startCast(o: CastOptions): Promise<Cast> {
  if (!o.usb && !o.pipe) throw new Error("startCast needs a USB device or a pipe");
  const where = o.pipe ? "network connection" : "USB video interface";
  const video = o.pipe ?? await usbVideo(o.usb!, o);
  const h = o.health;
  const nonce = newNonce();
  const reader = new Reader(nonce);
  let info: Info | null = null;
  let running = true;
  const ended = signal<string>();
  const gotInfo = signal<Info>();
  const gotFrame = signal<void>();

  // sends go out in order; a failed one is the receive loop's to report
  let tail: Promise<void> = Promise.resolve();
  const send = (b: Uint8Array) => (tail = tail.then(() => video.send(b)).catch(() => {}));
  const pinger = setInterval(() => send(ping(performance.now() * 1000)), PING_MS);

  const stop = async (why = "stopped") => {
    if (!running) return;
    running = false;
    clearInterval(pinger);
    send(quit());
    // the bridge may be gone or not reading: QUIT and the close are best-effort, bounded
    await Promise.race([tail, deadline(STOP_WAIT_MS, "").expired]);
    await Promise.race([video.close().catch(() => {}), deadline(STOP_WAIT_MS, "").expired]);
    h.end(why);
    ended.resolve(why);
  };

  (async () => {
    try {
      while (running) {
        const chunk = await video.recv();
        h.rx(chunk.length);
        for (const m of reader.push(chunk)) {
          if (m.type === "info") { info = m.info; h.start(m.info); gotInfo.resolve(m.info); }
          else if (m.type === "frame" && info) {
            const au = info.pixfmt === PIXFMT.H264 ? accessUnit(m.data) : null;
            h.frame(m.data.length, au ? au.key : true, m.ptsUs);
            o.onFrame(m.data, info, m.ptsUs, au);
            gotFrame.resolve();
          }
          else if (m.type === "stat") h.stat(m.stat);
          else if (m.type === "pong") h.clock.sample(m.pcUs, m.deviceUs, performance.now() * 1000);
          else if (m.type === "done") { await stop(`the goggles ended the cast: ${m.reason}`); return; }
        }
      }
    } catch (e) {
      if (running) await stop(`${o.pipe ? "network" : "USB"}: ${(e as Error).message}`);
    }
  })();

  /** The session up to `step`, or why it failed (the session is stopped then). */
  const until = async <T>(step: Promise<T>, d: Deadline): Promise<T> => {
    const r = await Promise.race([step, ended.promise, d.expired]);
    d.cancel();
    if (typeof r !== "string") return r;
    await stop(r);
    throw new Error(r);
  };

  send(ping(performance.now() * 1000));
  send(hello(nonce, o.want));
  const first = await until(gotInfo.promise, deadline(o.want.format === "nv12" ? NV12_INFO_MS : INFO_MS, `the Screen Cast bridge did not answer on the ${where}`));
  // INFO then DONE is a refusal for any format: a frame, or the end, decides
  await until(gotFrame.promise, deadline(FIRST_FRAME_MS, `no frame within ${FIRST_FRAME_MS / 1000} s`));
  if (reader.skipped) o.onLog?.(`skipped ${reader.skipped} bytes of an earlier session`);
  return { info: first, ended: ended.promise, stop };
}
