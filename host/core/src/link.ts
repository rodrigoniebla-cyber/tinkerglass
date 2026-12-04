/// <reference types="w3c-web-usb" />
// The control link: tinkerglass' control protocol (contract/tinkerglass-control.proto) on the two
// control interfaces of the tinkerglass USB mode, served on the goggles by core.link. One client
// for any byte pipe; `openInterface` gives one over the WebUSB API (navigator.usb in the browser),
// which also opens the video interface for PC Display.
//
// The messages are coded by hand (a protobuf runtime would be most of the code); the host tests
// run them against core.link's nanopb code (device/core/link/test).
import { device as contract } from "./contract.ts";

export const FRAME_MAGIC = 0x54;          // 'T'
export const FRAME_VERSION = 1;
export const FRAME_HEADER = 8;
export const PAYLOAD_MAX = contract.limits.link_payload_max;
export const PROTOCOL = 1;                // Protocol.PROTOCOL_V1

export const ROLE = { WEB_APP: 1, PC_APP: 2, CLI: 3 } as const;
export const CAPABILITY = { LAUNCH: 1, STATUS: 2, CONFIG: 3, FILES: 4, EVENTS: 5, RELOAD: 6, SCHEMA: 7, INSTALL: 8 } as const;
export const CODE = {
  OK: 0, UNKNOWN_REQUEST: 1, INVALID: 2, NOT_INSTALLED: 3, NO_UI: 4, ALREADY_RUNNING: 5, FAILED: 6, TIMEOUT: 7,
  DENIED: 8, NOT_FOUND: 9, IO: 10, INSTALL_VERIFY: 11, INSTALL_BUSY: 12,
} as const;
export const TOPIC = { STATUS: 1, CONFIG: 2 } as const;
/** bytes per ReadFile/WriteFile piece (the server's limit) */
export const FILE_CHUNK = 12 * 1024;

/** USB interface protocols of the tinkerglass interfaces (class ff, subclass 54). */
export const USB_CLASS = 0xff;
export const USB_SUBCLASS = 0x54;
export const USB_PROTOCOL = contract.usb.protocols;

// ---- protobuf wire format (the part this protocol uses) ---------------------------------

class Writer {
  private b: number[] = [];
  varint(v: number) {
    while (v >= 0x80) { this.b.push((v % 0x80) | 0x80); v = Math.floor(v / 0x80); }
    this.b.push(v);
    return this;
  }
  tag(field: number, wire: number) { return this.varint(field * 8 + wire); }
  uint(field: number, v: number) { return v ? this.tag(field, 0).varint(v) : this; }
  /** int64: a negative value is its 64-bit two's complement (ten bytes) */
  int64(field: number, v: number) {
    if (v >= 0) return this.uint(field, v);
    let x = BigInt.asUintN(64, BigInt(v));
    this.tag(field, 0);
    while (x >= 0x80n) { this.b.push(Number(x & 0x7fn) | 0x80); x >>= 7n; }
    this.b.push(Number(x));
    return this;
  }
  bool(field: number, v: boolean) { return v ? this.tag(field, 0).varint(1) : this; }
  bytes(field: number, v: Uint8Array) { this.tag(field, 2).varint(v.length); for (const x of v) this.b.push(x); return this; }
  string(field: number, v: string) { return v ? this.bytes(field, new TextEncoder().encode(v)) : this; }
  /** sub-messages are always written, also when empty (a oneof member that is set) */
  message(field: number, w: Writer) { return this.bytes(field, w.finish()); }
  finish() { return Uint8Array.from(this.b); }
}

type Field = { field: number; value: number | Uint8Array };
function* fields(b: Uint8Array): Generator<Field> {
  let i = 0;
  const varint = () => {
    let v = 0, mul = 1, byte;
    do {
      if (i >= b.length) throw new Error("truncated varint");
      byte = b[i++];
      v += (byte & 0x7f) * mul;
      mul *= 0x80;
    } while (byte & 0x80);
    return v;
  };
  while (i < b.length) {
    const key = varint(), field = Math.floor(key / 8), wire = key % 8;
    if (wire === 0) yield { field, value: varint() };
    else if (wire === 2) {
      const n = varint();
      if (i + n > b.length) throw new Error("truncated field");
      yield { field, value: b.subarray(i, i + n) };
      i += n;
    } else if (wire === 1) i += 8;
    else if (wire === 5) i += 4;
    else throw new Error(`wire type ${wire}`);
  }
}
const text = (v: number | Uint8Array) => (typeof v === "number" ? "" : new TextDecoder().decode(v));
const num = (v: number | Uint8Array) => (typeof v === "number" ? v : 0);
const sub = (v: number | Uint8Array) => (typeof v === "number" ? new Uint8Array() : v);

// ---- messages ------------------------------------------------------------------------------

export interface LaunchRequest {
  entry: string;
  args?: string[];
  replace?: boolean;
  readyTimeoutMs?: number;
}

export interface Welcome { protocol: number; version: string; interface: number; capabilities: number[] }
export interface App { entry: string; label: string; pid: number; ready: boolean }
export interface Status {
  version: string; session: string; healthy: boolean; apps: App[];
  /** `tgd status` as tgd prints it (JSON), "" from a server before it */
  tgd: string;
}
export interface SchemaField {
  key: string; type: "bool" | "int" | "enum" | "string"; label: string; defaultValue: string;
  options: string[]; min: number; max: number; step: number; unit: string; live: boolean;
}
export interface ModSchema { mod: string; name: string; fields: SchemaField[] }
export interface ConfigSet { values: Record<string, string>; reloadNeeded: boolean; reloading: boolean }
export interface FileData { exists: boolean; size: number; offset: number; data: Uint8Array }
export interface Installed { version: string }

export interface Response {
  id: number; code: number; message: string;
  launch?: { pid: number; ready: boolean };
  status?: Status;
  config?: Record<string, Record<string, string>>;
  configSet?: ConfigSet;
  file?: FileData;
  written?: { size: number };
  df?: string;
  schema?: ModSchema;
  installed?: Installed;
}
export type LinkEvent = { type: "status" } | { type: "config"; mod: string } | { type: "closing"; reason: string };
export type ServerMessage = { type: "welcome"; welcome: Welcome } | { type: "response"; response: Response }
  | { type: "event"; event: LinkEvent } | { type: "unknown" };

export interface WriteRequest { path: string; offset?: number; data?: Uint8Array; last?: boolean; remove?: boolean }

export const encode = {
  hello(role: number, client: string): Uint8Array {
    return new Writer().message(1, new Writer().uint(1, role).uint(2, PROTOCOL).string(3, client)).finish();
  },
  launch(id: number, l: LaunchRequest): Uint8Array {
    const m = new Writer().string(1, l.entry);
    for (const a of l.args ?? []) m.string(2, a);
    m.bool(3, !!l.replace).uint(4, l.readyTimeoutMs ?? 0);
    return new Writer().message(2, new Writer().uint(1, id).message(2, m)).finish();
  },
  status(id: number): Uint8Array {
    return request(id, 3, new Writer());
  },
  getConfig(id: number, mod = ""): Uint8Array {
    return request(id, 4, new Writer().string(1, mod));
  },
  setConfig(id: number, mod: string, values: Record<string, string>, apply: boolean): Uint8Array {
    const m = new Writer().string(1, mod);
    for (const [k, v] of Object.entries(values)) m.message(2, new Writer().string(1, k).string(2, v));
    return request(id, 5, m.bool(3, apply));
  },
  readFile(id: number, path: string, offset: number, length: number): Uint8Array {
    return request(id, 6, new Writer().string(1, path).int64(2, offset).uint(3, length));
  },
  writeFile(id: number, w: WriteRequest): Uint8Array {
    const m = new Writer().string(1, w.path).uint(2, w.offset ?? 0);
    if (w.data?.length) m.bytes(3, w.data);
    return request(id, 7, m.bool(4, !!w.last).bool(5, !!w.remove));
  },
  diskUsage(id: number): Uint8Array {
    return request(id, 8, new Writer());
  },
  reload(id: number): Uint8Array {
    return request(id, 9, new Writer());
  },
  getSchema(id: number, mod: string): Uint8Array {
    return request(id, 10, new Writer().string(1, mod));
  },
  install(id: number, stagePath: string): Uint8Array {
    return request(id, 11, new Writer().string(1, stagePath));
  },
  subscribe(topics: number[]): Uint8Array {
    const m = new Writer();
    for (const t of topics) m.tag(1, 0).varint(t);
    return new Writer().message(3, m).finish();
  },
};

/** ClientMessage.request: Request { id, <body field>: m } */
function request(id: number, body: number, m: Writer): Uint8Array {
  return new Writer().message(2, new Writer().uint(1, id).message(body, m)).finish();
}

/** repeated Setting { key = 1; value = 2 } of a message, as a record */
function settings(b: Uint8Array, field: number): Record<string, string> {
  const out: Record<string, string> = {};
  for (const f of fields(b)) {
    if (f.field !== field) continue;
    let k = "", v = "";
    for (const g of fields(sub(f.value))) {
      if (g.field === 1) k = text(g.value);
      else if (g.field === 2) v = text(g.value);
    }
    if (k) out[k] = v;
  }
  return out;
}

function decodeConfig(b: Uint8Array): Record<string, Record<string, string>> {
  const out: Record<string, Record<string, string>> = {};
  for (const f of fields(b)) {
    if (f.field !== 1) continue;
    let mod = "";
    for (const g of fields(sub(f.value))) if (g.field === 1) mod = text(g.value);
    if (mod) out[mod] = settings(sub(f.value), 2);
  }
  return out;
}

function decodeFile(b: Uint8Array): FileData {
  const d: FileData = { exists: false, size: 0, offset: 0, data: new Uint8Array() };
  for (const f of fields(b)) {
    if (f.field === 1) d.exists = num(f.value) !== 0;
    else if (f.field === 2) d.size = num(f.value);
    else if (f.field === 3) d.offset = num(f.value);
    else if (f.field === 4) d.data = sub(f.value).slice();
  }
  return d;
}

/** int32 from a varint (a negative one arrives as its 64-bit two's complement) */
const int32 = (v: number | Uint8Array) => { const n = num(v); return n > 0x7fffffff ? n - 2 ** 64 : n; };

function decodeSchema(b: Uint8Array): ModSchema {
  const m: ModSchema = { mod: "", name: "", fields: [] };
  for (const f of fields(b)) {
    if (f.field === 1) m.mod = text(f.value);
    else if (f.field === 2) m.name = text(f.value);
    else if (f.field === 3) {
      const x: SchemaField = { key: "", type: "string", label: "", defaultValue: "", options: [], min: 0, max: 0, step: 0, unit: "", live: false };
      for (const g of fields(sub(f.value))) {
        if (g.field === 1) x.key = text(g.value);
        else if (g.field === 2) x.type = text(g.value) as SchemaField["type"];
        else if (g.field === 3) x.label = text(g.value);
        else if (g.field === 4) x.defaultValue = text(g.value);
        else if (g.field === 5) x.options.push(text(g.value));
        else if (g.field === 6) x.min = int32(g.value);
        else if (g.field === 7) x.max = int32(g.value);
        else if (g.field === 8) x.step = int32(g.value);
        else if (g.field === 9) x.unit = text(g.value);
        else if (g.field === 10) x.live = num(g.value) !== 0;
      }
      m.fields.push(x);
    }
  }
  return m;
}

function decodeEvent(b: Uint8Array): LinkEvent | null {
  for (const f of fields(b)) {
    if (f.field === 1) return { type: "status" };
    if (f.field === 2) {
      let mod = "";
      for (const g of fields(sub(f.value))) if (g.field === 1) mod = text(g.value);
      return { type: "config", mod };
    }
    if (f.field === 3) {
      let reason = "";
      for (const g of fields(sub(f.value))) if (g.field === 1) reason = text(g.value);
      return { type: "closing", reason };
    }
  }
  return null;
}

function decodeStatus(b: Uint8Array): Status {
  const s: Status = { version: "", session: "", healthy: false, apps: [], tgd: "" };
  for (const { field, value } of fields(b)) {
    if (field === 1) s.version = text(value);
    else if (field === 2) s.session = text(value);
    else if (field === 3) s.healthy = num(value) !== 0;
    else if (field === 4) {
      const a: App = { entry: "", label: "", pid: 0, ready: false };
      for (const f of fields(sub(value))) {
        if (f.field === 1) a.entry = text(f.value);
        else if (f.field === 2) a.label = text(f.value);
        else if (f.field === 3) a.pid = num(f.value);
        else if (f.field === 4) a.ready = num(f.value) !== 0;
      }
      s.apps.push(a);
    } else if (field === 5) s.tgd = text(value);
  }
  return s;
}

export function decode(b: Uint8Array): ServerMessage {
  for (const { field, value } of fields(b)) {
    if (field === 1) {
      const w: Welcome = { protocol: 0, version: "", interface: 0, capabilities: [] };
      for (const f of fields(sub(value))) {
        if (f.field === 1) w.protocol = num(f.value);
        else if (f.field === 2) w.version = text(f.value);
        else if (f.field === 3) w.interface = num(f.value);
        else if (f.field === 4) {
          if (typeof f.value === "number") w.capabilities.push(f.value);
          else { for (const c of fields(packed(f.value))) w.capabilities.push(num(c.value)); }
        }
      }
      return { type: "welcome", welcome: w };
    }
    if (field === 2) {
      const r: Response = { id: 0, code: 0, message: "" };
      for (const f of fields(sub(value))) {
        if (f.field === 1) r.id = num(f.value);
        else if (f.field === 2) r.code = num(f.value);
        else if (f.field === 3) r.message = text(f.value);
        else if (f.field === 4) {
          const l = { pid: 0, ready: false };
          for (const g of fields(sub(f.value))) {
            if (g.field === 1) l.pid = num(g.value);
            else if (g.field === 2) l.ready = num(g.value) !== 0;
          }
          r.launch = l;
        } else if (f.field === 5) r.status = decodeStatus(sub(f.value));
        else if (f.field === 6) r.config = decodeConfig(sub(f.value));
        else if (f.field === 7) {
          const v = sub(f.value);
          const cs: ConfigSet = { values: settings(v, 1), reloadNeeded: false, reloading: false };
          for (const g of fields(v)) {
            if (g.field === 2) cs.reloadNeeded = num(g.value) !== 0;
            else if (g.field === 3) cs.reloading = num(g.value) !== 0;
          }
          r.configSet = cs;
        } else if (f.field === 8) r.file = decodeFile(sub(f.value));
        else if (f.field === 9) {
          r.written = { size: 0 };
          for (const g of fields(sub(f.value))) if (g.field === 1) r.written.size = num(g.value);
        } else if (f.field === 10) {
          r.df = "";
          for (const g of fields(sub(f.value))) if (g.field === 1) r.df = text(g.value);
        } else if (f.field === 11) r.schema = decodeSchema(sub(f.value));
        else if (f.field === 12) {
          r.installed = { version: "" };
          for (const g of fields(sub(f.value))) if (g.field === 1) r.installed.version = text(g.value);
        }
      }
      return { type: "response", response: r };
    }
    if (field === 3) {
      const ev = decodeEvent(sub(value));
      return ev ? { type: "event", event: ev } : { type: "unknown" };
    }
  }
  return { type: "unknown" };
}

/** A packed repeated varint field, re-tagged so `fields` reads it (field 1 for each). */
function packed(b: Uint8Array): Uint8Array {
  const out: number[] = [];
  let i = 0;
  while (i < b.length) {
    out.push(0x08);
    do { out.push(b[i]); } while (b[i++] & 0x80 && i < b.length);
  }
  return Uint8Array.from(out);
}

// ---- framing -------------------------------------------------------------------------------

export function frame(payload: Uint8Array): Uint8Array {
  if (payload.length > PAYLOAD_MAX) throw new Error(`control message of ${payload.length} bytes is too large`);
  const out = new Uint8Array(FRAME_HEADER + payload.length);
  const dv = new DataView(out.buffer);
  out[0] = FRAME_MAGIC; out[1] = FRAME_VERSION;
  dv.setUint16(2, 0, true);
  dv.setUint32(4, payload.length, true);
  out.set(payload, FRAME_HEADER);
  return out;
}

/** Joins transfers into frames; drops what is not a frame (another version, unknown flags). */
export class FrameReader {
  private buf = new Uint8Array(0);
  push(chunk: Uint8Array): Uint8Array[] {
    const joined = new Uint8Array(this.buf.length + chunk.length);
    joined.set(this.buf); joined.set(chunk, this.buf.length);
    this.buf = joined;
    const out: Uint8Array[] = [];
    for (;;) {
      if (this.buf.length >= 1 && this.buf[0] !== FRAME_MAGIC) { this.buf = new Uint8Array(0); break; }
      if (this.buf.length < FRAME_HEADER) break;
      const dv = new DataView(this.buf.buffer, this.buf.byteOffset, this.buf.byteLength);
      const n = dv.getUint32(4, true);
      if (this.buf[1] !== FRAME_VERSION || dv.getUint16(2, true) !== 0 || n > PAYLOAD_MAX) { this.buf = new Uint8Array(0); break; }
      if (this.buf.length < FRAME_HEADER + n) break;
      out.push(this.buf.slice(FRAME_HEADER, FRAME_HEADER + n));
      this.buf = this.buf.slice(FRAME_HEADER + n);
    }
    return out;
  }
}

// ---- client --------------------------------------------------------------------------------

/** One transfer out, one transfer in (`recv` resolves with whatever the next transfer brought). */
export interface Pipe {
  send(data: Uint8Array): Promise<void>;
  recv(): Promise<Uint8Array>;
  close(): Promise<void>;
}

export class LinkError extends Error {
  readonly code?: number;
  constructor(message: string, code?: number) { super(message); this.code = code; }
}

const withTimeout = <T>(p: Promise<T>, ms: number, what: string) =>
  new Promise<T>((ok, fail) => {
    const t = setTimeout(() => fail(new LinkError(what)), ms);
    p.then((v) => { clearTimeout(t); ok(v); }, (e) => { clearTimeout(t); fail(e); });
  });

export class ControlLink {
  private reader = new FrameReader();
  private queue: Uint8Array[] = [];
  private nextId = 1;
  private pending = new Map<number, (r: Response) => void>();
  private listeners = new Set<(e: LinkEvent) => void>();
  private pumping = false;
  private closed = false;
  /** set once the link failed (the goggles went away, or the session ended) */
  lost: Error | null = null;
  welcome?: Welcome;

  readonly pipe: Pipe;
  constructor(pipe: Pipe) { this.pipe = pipe; }

  /** Is this request known to the server (its Welcome lists the capability)? */
  can(capability: number) { return !!this.welcome?.capabilities.includes(capability); }

  /** Events of the subscribed topics, and a closing/lost notice; returns the unsubscribe. */
  onEvent(fn: (e: LinkEvent) => void): () => void {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  }

  /** After Hello: one reader hands answers to their requests and events to the listeners. */
  private pump() {
    if (this.pumping) return;
    this.pumping = true;
    void (async () => {
      try {
        for (;;) {
          const m = await this.next();
          if (m.type === "response") {
            const done = this.pending.get(m.response.id);
            if (done) { this.pending.delete(m.response.id); done(m.response); }
          } else if (m.type === "event") {
            for (const l of this.listeners) l(m.event);
          }
        }
      } catch (e) {
        this.lost = e instanceof Error ? e : new Error(String(e));
        if (!this.closed) for (const l of this.listeners) l({ type: "closing", reason: this.lost.message });
      }
    })();
  }

  private async next(): Promise<ServerMessage> {
    while (!this.queue.length) this.queue.push(...this.reader.push(await this.pipe.recv()));
    return decode(this.queue.shift()!);
  }

  /** Hello → Welcome; afterwards a reader runs for answers and events. A goggle without a
   *  session does not answer: then this times out. The write is inside the timeout too: with the
   *  USB mode on but nothing serving the interface (mods stopped or uninstalled) the bulk write
   *  itself never completes. */
  async hello(role: number, client: string, timeoutMs = 2000): Promise<Welcome> {
    let step = "write";
    const exchange = (async () => {
      await this.pipe.send(frame(encode.hello(role, client)));
      step = "reply";
      for (;;) {                              // skip a reply that was queued for an earlier client
        const m = await this.next();
        if (m.type === "welcome") return m.welcome;
      }
    })();
    // say which step stalled: a write that never completes (the PC side: the driver, another
    // program touching the device) is not the same as a goggles side that does not reply
    let timer: ReturnType<typeof setTimeout> | undefined;
    const cut = new Promise<never>((_, no) => { timer = setTimeout(() => no(new LinkError(step === "write"
      ? "the USB write to the control interface never completed: the mods are not running, or the USB connection is stuck (replug the goggles)"
      : "the goggles took the hello but did not answer on the control interface: are the tinkerglass mods running?")), timeoutMs); });
    try {
      this.welcome = await Promise.race([exchange, cut]);
    } finally {
      clearTimeout(timer);
    }
    this.pump();
    return this.welcome;
  }

  private async request(encodeFn: (id: number) => Uint8Array, timeoutMs: number): Promise<Response> {
    if (this.lost) throw new LinkError(`the control link is gone: ${this.lost.message}`);
    const id = this.nextId++;
    const wait = new Promise<Response>((ok) => this.pending.set(id, ok));
    // the write is inside the timeout too: with the USB mode on but nothing serving the
    // interface (mods stopped or uninstalled) the bulk write itself never completes, and a
    // status poll that waited for it would never count a failure (see hello())
    const exchange = (async () => { await this.pipe.send(frame(encodeFn(id))); return await wait; })();
    try {
      return await withTimeout(exchange, timeoutMs, "the goggles did not answer the request in time");
    } finally {
      this.pending.delete(id);
    }
  }

  private async ok(encodeFn: (id: number) => Uint8Array, what: string, timeoutMs = 5000): Promise<Response> {
    const r = await this.request(encodeFn, timeoutMs);
    if (r.code !== CODE.OK) throw new LinkError(r.message || `${what} failed (code ${r.code})`, r.code);
    return r;
  }

  async subscribe(topics: number[]) {
    await this.pipe.send(frame(encode.subscribe(topics)));
  }

  /** Every setting of a mod (or of every mod with settings), defaults filled in. */
  async getConfig(mod = ""): Promise<Record<string, Record<string, string>>> {
    return (await this.ok((id) => encode.getConfig(id, mod), "reading the settings")).config ?? {};
  }

  /** Change some settings of a mod (checked on the goggles); `apply` reloads the UI when one
   *  that is not live changed. */
  async setConfig(mod: string, values: Record<string, string>, apply: boolean): Promise<ConfigSet> {
    const r = await this.ok((id) => encode.setConfig(id, mod, values, apply), "saving the settings");
    return r.configSet ?? { values: {}, reloadNeeded: false, reloading: false };
  }

  /** One piece of a file (offset < 0: from the end). */
  async readFile(path: string, offset = 0, length = FILE_CHUNK): Promise<FileData> {
    return (await this.ok((id) => encode.readFile(id, path, offset, length), `reading ${path}`)).file
      ?? { exists: false, size: 0, offset: 0, data: new Uint8Array() };
  }

  /** A whole file, piece by piece (null: there is none). /proc files report no size: read until
   *  a short piece. */
  async readWhole(path: string, max = 32 * 1024 * 1024): Promise<Uint8Array | null> {
    const parts: Uint8Array[] = [];
    let off = 0;
    for (;;) {
      const d = await this.readFile(path, off);
      if (!d.exists) return null;
      parts.push(d.data);
      off += d.data.length;
      if (!d.data.length || d.data.length < FILE_CHUNK || off >= d.size && d.size > 0 || off >= max) break;
    }
    const out = new Uint8Array(off);
    let at = 0;
    for (const p of parts) { out.set(p, at); at += p.length; }
    return out;
  }

  /** Write a whole file (next to it, renamed at the end: never half a file). */
  async writeFile(path: string, data: Uint8Array, progress?: (done: number, total: number) => void) {
    let off = 0;
    do {
      const piece = data.subarray(off, off + FILE_CHUNK);
      const last = off + piece.length >= data.length;
      await this.ok((id) => encode.writeFile(id, { path, offset: off, data: piece, last }), `writing ${path}`);
      off += piece.length;
      progress?.(off, data.length);
    } while (off < data.length);
  }

  async removeFile(path: string) {
    await this.ok((id) => encode.writeFile(id, { path, remove: true }), `deleting ${path}`);
  }

  /** `df -k` of the goggles */
  async diskUsage(): Promise<string> {
    return (await this.ok((id) => encode.diskUsage(id), "reading the disk usage")).df ?? "";
  }

  /** What a mod's settings are (types, labels, choices, ranges, defaults), from the installed schema. */
  async getSchema(mod: string): Promise<ModSchema> {
    const r = await this.ok((id) => encode.getSchema(id, mod), `reading the settings of ${mod}`);
    return r.schema ?? { mod, name: mod, fields: [] };
  }

  /** Reload the goggles' UI with the mods (as a changed setting that is not live needs). */
  async reload() {
    await this.ok((id) => encode.reload(id), "the reload");
  }

  /** Commit a bundle already staged inside tgd's staging dir; resolves with the new current version. */
  async install(stagePath: string): Promise<Installed> {
    const r = await this.ok((id) => encode.install(id, stagePath), `installing ${stagePath}`, 120_000);
    return r.installed ?? { version: "" };
  }

  /** Start an app as a menu tap does; resolves with its pid once it reported ready. */
  async launch(l: LaunchRequest): Promise<{ pid: number; ready: boolean; code: number }> {
    const r = await this.request((id) => encode.launch(id, l), (l.readyTimeoutMs ?? 0) + 6000);
    if (r.code !== CODE.OK && r.code !== CODE.ALREADY_RUNNING) throw new LinkError(r.message || `launch failed (code ${r.code})`, r.code);
    return { pid: r.launch?.pid ?? 0, ready: r.launch?.ready ?? false, code: r.code };
  }

  async status(timeoutMs = 8000): Promise<Status> {
    const r = await this.request((id) => encode.status(id), timeoutMs);
    if (r.code !== CODE.OK || !r.status) throw new LinkError(r.message || `status failed (code ${r.code})`, r.code);
    return r.status;
  }

  /** Let go of the interface; the reader's pending read ends without a "closing" event. */
  close() {
    this.closed = true;
    return this.pipe.close();
  }
}

// ---- WebUSB --------------------------------------------------------------------------------

export interface UsbInterface extends Pipe {
  readonly interfaceNumber: number;
  readonly packetSize: number;
}

/** Claim one tinkerglass interface (by class/subclass/protocol, never by number) of an open or
 *  closed device and make a pipe of its bulk pair. Other interfaces stay untouched (Chrome
 *  claims per interface, so the web app's ADB and another program's interfaces keep working). */
export async function openInterface(dev: USBDevice, protocol: number, what = "interface"): Promise<UsbInterface> {
  if (!dev.opened) await dev.open();
  if (!dev.configuration) await dev.selectConfiguration(1);
  const iface = dev.configuration!.interfaces.find((i) => {
    const a = i.alternates[0];
    return a && a.interfaceClass === USB_CLASS && a.interfaceSubclass === USB_SUBCLASS && a.interfaceProtocol === protocol;
  });
  if (!iface) throw new LinkError(`the goggles have no tinkerglass ${what}: they are not in the tinkerglass USB mode (start the mods at power-on)`);
  const alt = iface.alternates[0];
  const epIn = alt.endpoints.find((e) => e.direction === "in" && e.type === "bulk");
  const epOut = alt.endpoints.find((e) => e.direction === "out" && e.type === "bulk");
  if (!epIn || !epOut) throw new LinkError(`the tinkerglass ${what} has no bulk endpoint pair`);
  try {
    await dev.claimInterface(iface.interfaceNumber);
  } catch (e) {
    // ADB (an adb server) never holds it: Chrome and adb claim per interface
    throw new LinkError(`The goggles' ${what} is in use by another program; stop it, then try again:\n` +
      "- eyepiece-pc streaming to the goggles\n" +
      "- another tab or window with this app\n" +
      "- none of these: replug the goggles");
  }
  const packetSize = epOut.packetSize || 512;
  let closed = false;
  // Keep several bulk IN transfers in flight so the kernel URB pool stays full
  // and the device-side send() doesn't stall while we hand one completion up to
  // the parser. Four × 64 KiB tracks a 1080p MJPEG frame without needing a
  // bigger per-call allocation.
  const PIPELINE = 4;
  const pump = (): Promise<USBInTransferResult> => dev.transferIn(epIn.endpointNumber, 64 * 1024);
  const inflight: Promise<USBInTransferResult>[] = [];
  for (let i = 0; i < PIPELINE; i++) inflight.push(pump());
  return {
    interfaceNumber: iface.interfaceNumber,
    packetSize,
    async send(data: Uint8Array) {
      const r = await dev.transferOut(epOut.endpointNumber, data as Uint8Array<ArrayBuffer>);
      if (r.status !== "ok") throw new LinkError(`USB write: ${r.status}`);
      if (data.length % packetSize === 0) await dev.transferOut(epOut.endpointNumber, new Uint8Array(0));
    },
    async recv() {
      const r = await inflight.shift()!;
      if (!closed) inflight.push(pump());
      if (r.status !== "ok") throw new LinkError(`USB read: ${r.status}`);
      return r.data ? new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength) : new Uint8Array(0);
    },
    async close() {
      if (closed) return;
      closed = true;
      try { await dev.releaseInterface(iface.interfaceNumber); } catch { /* already gone */ }
      // Drain any remaining in-flight promises so they don't leak as unhandled rejections.
      // The interface release above causes the kernel to cancel them with a non-ok status.
      while (inflight.length) { try { await inflight.shift(); } catch { /* cancelled */ } }
    },
  };
}

/** The control link on control 0 (the web app's) or 1, after Hello. */
export async function connectControl(dev: USBDevice, which: 0 | 1, role: number, client: string): Promise<ControlLink> {
  const pipe = await openInterface(dev, which === 0 ? USB_PROTOCOL.control0 : USB_PROTOCOL.control1, `control ${which} interface`);
  const link = new ControlLink(pipe);
  try {
    await link.hello(role, client);
  } catch (e) {
    // a transfer that never completes can hold the close as well: do not wait for it
    await Promise.race([pipe.close().catch(() => {}), new Promise((r) => setTimeout(r, 1500))]);
    throw e;
  }
  return link;
}
