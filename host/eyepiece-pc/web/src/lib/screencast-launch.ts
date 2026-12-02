// Minimal client for tinkerglass's control interface over WebUSB: Hello +
// Launch, so the Receive panel can start the Screen Cast bridge on the
// goggles without the user opening More → Screen Cast first.
//
// The control protocol is defined in tinkerglass' contract/tinkerglass-control.proto
// (a copy is in eyepiece-pc/contract/). We only need a handful of messages
// (Hello, Launch, Request, ClientMessage, Welcome, Response, ServerMessage),
// so we hand-encode and -decode them inline instead of pulling in another
// protobufjs schema. Framing: 'T' | version 1 | u16le flags | u32le length |
// `length` bytes of protobuf. Payloads are at most 16 KiB.
//
// Interfaces on the DJI Goggles 3 tinkerglass USB mode:
//   control 0 (class=ff, subclass=54, protocol=01): web app / `tg`
//   control 1 (class=ff, subclass=54, protocol=02): PC app (eyepiece-pc Rust)
//   video    (class=ff, subclass=ff, protocol=03): per-session bulk endpoints
//
// The web UI must use control 0; eyepiece-pc's Rust keeps control 1 open as
// its shared ControlLink. Both reach the same core.link server.

const DJI_VID = 0x2ca3;
const CONTROL_CLASS = 0xff;
const CONTROL_SUBCLASS = 0x54;
const CONTROL_PROTOCOL_WEB = 0x01;

const FRAME_MAGIC = 0x54; // 'T'
const FRAME_VERSION = 0x01;
const FRAME_HEADER = 8;
const PAYLOAD_MAX = 16384;

// contract/tinkerglass-control.proto -- Role enum
const ROLE_WEB_APP = 1;
// Protocol enum: PROTOCOL_V1 = 1.
const PROTOCOL_V1 = 1;

// Response codes we care about. Keep in sync with tinkerglass-control.proto Code.
const CODE_OK = 0;
const CODE_NOT_INSTALLED = 3;
const CODE_NO_UI = 4;
const CODE_ALREADY_RUNNING = 5;

// ---- protobuf wire helpers ------------------------------------------------
// Only what Hello/Request/Launch/Response need: varint, length-delimited
// (string / nested message), and the tag (field_number << 3 | wire_type).

const WIRE_VARINT = 0;
const WIRE_LEN = 2;

function tag(field: number, wire: number): number {
  return (field << 3) | wire;
}

function writeVarint(out: number[], v: number): void {
  // v is small (field tags, short strings); no bigint path needed.
  let x = v >>> 0;
  while (x > 0x7f) {
    out.push((x & 0x7f) | 0x80);
    x >>>= 7;
  }
  out.push(x & 0x7f);
}

function writeUint32Field(out: number[], field: number, v: number): void {
  if (!v) return; // proto3 default: skip
  writeVarint(out, tag(field, WIRE_VARINT));
  writeVarint(out, v);
}

function writeBoolField(out: number[], field: number, v: boolean): void {
  if (!v) return;
  writeVarint(out, tag(field, WIRE_VARINT));
  writeVarint(out, 1);
}

function writeStringField(out: number[], field: number, s: string): void {
  if (!s.length) return;
  const bytes = new TextEncoder().encode(s);
  writeVarint(out, tag(field, WIRE_LEN));
  writeVarint(out, bytes.length);
  for (const b of bytes) out.push(b);
}

function writeBytesField(out: number[], field: number, data: readonly number[]): void {
  writeVarint(out, tag(field, WIRE_LEN));
  writeVarint(out, data.length);
  for (const b of data) out.push(b);
}

// Reader: a small cursor over a Uint8Array.
class Reader {
  constructor(private readonly buf: Uint8Array, private pos = 0, private end = buf.length) {}

  remaining(): number {
    return this.end - this.pos;
  }

  readVarint(): number {
    let shift = 0;
    let result = 0;
    while (this.pos < this.end) {
      const b = this.buf[this.pos++];
      result |= (b & 0x7f) << shift;
      if ((b & 0x80) === 0) return result >>> 0;
      shift += 7;
      if (shift > 35) throw new Error("varint too long");
    }
    throw new Error("truncated varint");
  }

  readLenBytes(): Uint8Array {
    const len = this.readVarint();
    if (len > this.remaining()) throw new Error("truncated length-delimited field");
    const slice = this.buf.subarray(this.pos, this.pos + len);
    this.pos += len;
    return slice;
  }

  readString(): string {
    return new TextDecoder().decode(this.readLenBytes());
  }

  subReader(): Reader {
    const bytes = this.readLenBytes();
    return new Reader(bytes);
  }

  skipField(wire: number): void {
    if (wire === WIRE_VARINT) this.readVarint();
    else if (wire === WIRE_LEN) this.readLenBytes();
    else if (wire === 1) this.pos += 8; // 64-bit
    else if (wire === 5) this.pos += 4; // 32-bit
    else throw new Error(`unknown wire type ${wire}`);
  }
}

// ---- messages -------------------------------------------------------------

function encodeHello(client: string): number[] {
  // Hello { role=1, protocol=2, client=3 }
  const body: number[] = [];
  writeUint32Field(body, 1, ROLE_WEB_APP);
  writeUint32Field(body, 2, PROTOCOL_V1);
  writeStringField(body, 3, client);
  return body;
}

function encodeLaunch(entry: string, args: readonly string[], replace: boolean, readyMs: number): number[] {
  // Launch { entry=1, args=2 (repeated), replace=3, ready_timeout_ms=4 }
  const body: number[] = [];
  writeStringField(body, 1, entry);
  for (const a of args) writeStringField(body, 2, a);
  writeBoolField(body, 3, replace);
  writeUint32Field(body, 4, readyMs);
  return body;
}

function encodeRequestLaunch(id: number, entry: string, args: readonly string[], replace: boolean, readyMs: number): number[] {
  // Request { id=1, launch=2 }
  const body: number[] = [];
  writeUint32Field(body, 1, id);
  writeBytesField(body, 2, encodeLaunch(entry, args, replace, readyMs));
  return body;
}

function encodeClientMessageHello(client: string): Uint8Array {
  // ClientMessage { hello=1 }
  const body: number[] = [];
  writeBytesField(body, 1, encodeHello(client));
  return Uint8Array.from(body);
}

function encodeClientMessageRequestLaunch(id: number, entry: string, args: readonly string[], replace: boolean, readyMs: number): Uint8Array {
  // ClientMessage { request=2 }
  const body: number[] = [];
  writeBytesField(body, 2, encodeRequestLaunch(id, entry, args, replace, readyMs));
  return Uint8Array.from(body);
}

type ParsedResponse = { id: number; code: number; message: string };
type ParsedWelcome = { protocol: number; version: string; iface: number };

function decodeServerMessage(data: Uint8Array): { welcome?: ParsedWelcome; response?: ParsedResponse } {
  // ServerMessage { welcome=1, response=2, event=3 }
  const r = new Reader(data);
  let welcome: ParsedWelcome | undefined;
  let response: ParsedResponse | undefined;
  while (r.remaining() > 0) {
    const t = r.readVarint();
    const field = t >>> 3;
    const wire = t & 7;
    if (field === 1 && wire === WIRE_LEN) {
      // Welcome { protocol=1, version=2, interface=3, capabilities=4 }
      const sub = r.subReader();
      let protocol = 0;
      let version = "";
      let iface = 0;
      while (sub.remaining() > 0) {
        const tt = sub.readVarint();
        const f = tt >>> 3, w = tt & 7;
        if (f === 1 && w === WIRE_VARINT) protocol = sub.readVarint();
        else if (f === 2 && w === WIRE_LEN) version = sub.readString();
        else if (f === 3 && w === WIRE_VARINT) iface = sub.readVarint();
        else sub.skipField(w);
      }
      welcome = { protocol, version, iface };
    } else if (field === 2 && wire === WIRE_LEN) {
      // Response { id=1, code=2, message=3, body... }
      const sub = r.subReader();
      let id = 0, code = 0, message = "";
      while (sub.remaining() > 0) {
        const tt = sub.readVarint();
        const f = tt >>> 3, w = tt & 7;
        if (f === 1 && w === WIRE_VARINT) id = sub.readVarint();
        else if (f === 2 && w === WIRE_VARINT) code = sub.readVarint();
        else if (f === 3 && w === WIRE_LEN) message = sub.readString();
        else sub.skipField(w);
      }
      response = { id, code, message };
    } else {
      r.skipField(wire);
    }
  }
  return { welcome, response };
}

// ---- framing --------------------------------------------------------------

function buildFrame(payload: Uint8Array): Uint8Array<ArrayBuffer> {
  if (payload.length > PAYLOAD_MAX) throw new Error(`control payload too large (${payload.length} bytes)`);
  // Allocate with an explicit ArrayBuffer so transferOut accepts it under
  // DOM lib's narrow BufferSource (not SharedArrayBuffer).
  const out = new Uint8Array(new ArrayBuffer(FRAME_HEADER + payload.length));
  out[0] = FRAME_MAGIC;
  out[1] = FRAME_VERSION;
  out[2] = 0; out[3] = 0; // flags
  const n = payload.length;
  out[4] = n & 0xff;
  out[5] = (n >>> 8) & 0xff;
  out[6] = (n >>> 16) & 0xff;
  out[7] = (n >>> 24) & 0xff;
  out.set(payload, FRAME_HEADER);
  return out;
}

/** Parses one frame off the head of `buf`. Returns the payload and the bytes consumed, or null if more is needed. */
function takeFrame(buf: Uint8Array): { payload: Uint8Array; consumed: number } | null {
  if (buf.length < FRAME_HEADER) return null;
  if (buf[0] !== FRAME_MAGIC || buf[1] !== FRAME_VERSION) {
    throw new Error(`bad control frame (magic=${buf[0]} ver=${buf[1]})`);
  }
  const len = buf[4] | (buf[5] << 8) | (buf[6] << 16) | (buf[7] << 24);
  if (len < 0 || len > PAYLOAD_MAX) throw new Error(`bogus control frame length ${len}`);
  if (buf.length < FRAME_HEADER + len) return null;
  return { payload: buf.subarray(FRAME_HEADER, FRAME_HEADER + len), consumed: FRAME_HEADER + len };
}

// ---- WebUSB interface pick ------------------------------------------------

function pickControlInterface(dev: USBDevice): { iface: number; epIn: number; epOut: number } {
  const cfg = dev.configuration;
  if (!cfg) throw new Error("the goggles have no active USB configuration");
  for (const it of cfg.interfaces) {
    for (const alt of it.alternates) {
      if (alt.interfaceClass !== CONTROL_CLASS) continue;
      if (alt.interfaceSubclass !== CONTROL_SUBCLASS) continue;
      if (alt.interfaceProtocol !== CONTROL_PROTOCOL_WEB) continue;
      let ein = -1, eout = -1;
      for (const ep of alt.endpoints) {
        if (ep.type !== "bulk") continue;
        if (ep.direction === "in") ein = ep.endpointNumber;
        else eout = ep.endpointNumber;
      }
      if (ein >= 0 && eout >= 0) return { iface: it.interfaceNumber, epIn: ein, epOut: eout };
    }
  }
  throw new Error("the tinkerglass control 0 interface is not present (goggles in DJI's USB mode?)");
}

// ---- public API -----------------------------------------------------------

export type LaunchResult = {
  /** The Launch pid on the goggles, 0 if the server did not report one. */
  pid: number;
  /** Tinkerglass version string from Welcome. */
  version: string;
  /** True when the bridge was already running (replace handled it). */
  alreadyRunning: boolean;
};

/** Open the goggles' control 0 interface, say Hello, send Launch, close. */
export async function launchOnGoggles(
  dev: USBDevice,
  entry: string,
  args: readonly string[],
  opts: { readyTimeoutMs?: number; client?: string } = {},
): Promise<LaunchResult> {
  if (dev.vendorId !== DJI_VID) throw new Error("not a DJI device");
  if (!dev.opened) await dev.open();
  if (!dev.configuration) await dev.selectConfiguration(1);
  const { iface, epIn, epOut } = pickControlInterface(dev);
  await dev.claimInterface(iface);
  try {
    // Hello.
    const hello = encodeClientMessageHello(opts.client ?? "eyepiece-pc web");
    await dev.transferOut(epOut, buildFrame(hello));

    const readyMs = Math.min(15_000, Math.max(0, opts.readyTimeoutMs ?? 10_000));
    let welcome: ParsedWelcome | undefined;
    let response: ParsedResponse | undefined;
    const launchId = Math.floor(Math.random() * 0x7fffffff) >>> 0;
    const req = encodeClientMessageRequestLaunch(launchId, entry, args, true, readyMs);
    // Send the Launch now; Welcome and Response can come back in either order.
    await dev.transferOut(epOut, buildFrame(req));

    // Read until we have both a Welcome and the Response that matches our id.
    const deadline = performance.now() + readyMs + 8_000;
    let carry = new Uint8Array(0);
    while ((!welcome || !response || response.id !== launchId) && performance.now() < deadline) {
      const r = await dev.transferIn(epIn, 64 * 1024);
      if (r.status !== "ok" || !r.data) throw new Error(`control read: ${r.status}`);
      const chunk = new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength);
      if (!chunk.length) continue;
      const merged = new Uint8Array(carry.length + chunk.length);
      merged.set(carry, 0); merged.set(chunk, carry.length);
      carry = merged;
      for (;;) {
        const taken = takeFrame(carry);
        if (!taken) break;
        const parsed = decodeServerMessage(taken.payload);
        if (parsed.welcome) welcome = parsed.welcome;
        if (parsed.response && parsed.response.id === launchId) response = parsed.response;
        carry = carry.subarray(taken.consumed);
      }
    }
    if (!welcome) throw new Error("the goggles did not answer the control Hello (tinkerglass not running?)");
    if (!response) throw new Error("the goggles did not answer the Launch request in time");
    if (response.code === CODE_NOT_INSTALLED) {
      throw new Error(
        `the Screen Cast mod is not installed on the goggles: install tinkerglass with the ` +
          `screencast mod (\`tg dev push --experimental screencast\` from the tinkerglass repo)`,
      );
    }
    if (response.code === CODE_NO_UI) {
      throw new Error(
        `no tinkerglass session on the goggles: start the tinkerglass menu, then try again`,
      );
    }
    if (response.code !== CODE_OK && response.code !== CODE_ALREADY_RUNNING) {
      throw new Error(response.message || `launch failed (code ${response.code})`);
    }
    return { pid: 0, version: welcome.version, alreadyRunning: response.code === CODE_ALREADY_RUNNING };
  } finally {
    try { await dev.releaseInterface(iface); } catch { /* */ }
  }
}

// Visible for tests in this directory.
export const __test__ = {
  buildFrame, takeFrame, encodeClientMessageHello, encodeClientMessageRequestLaunch, decodeServerMessage, Reader,
};
