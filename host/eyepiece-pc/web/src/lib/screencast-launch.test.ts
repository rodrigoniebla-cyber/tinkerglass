import { describe, expect, it } from "vitest";
import { __test__ } from "./screencast-launch";

const { buildFrame, takeFrame, encodeClientMessageHello, encodeClientMessageRequestLaunch, decodeServerMessage } = __test__;

// Hand-computed proto3 wire bytes for Hello{role=1, protocol=1, client="test"} inside
// ClientMessage{hello=<Hello>}: the outer field 1 is length-delimited, 10 bytes.
const HELLO_TEST_EXPECTED = new Uint8Array([
  0x0a, 0x0a,                                     // ClientMessage field 1 (hello), len=10
  0x08, 0x01,                                     //   Hello.role = 1
  0x10, 0x01,                                     //   Hello.protocol = 1
  0x1a, 0x04, 0x74, 0x65, 0x73, 0x74,             //   Hello.client = "test"
]);

describe("screencast-launch protobuf", () => {
  it("encodes ClientMessage{hello} with the expected wire bytes", () => {
    const got = encodeClientMessageHello("test");
    expect(Array.from(got)).toEqual(Array.from(HELLO_TEST_EXPECTED));
  });

  it("drops proto3 defaults (empty client string)", () => {
    // Hello.client = "" is omitted; result is ClientMessage{hello=Hello{role=1, protocol=1}}.
    const got = encodeClientMessageHello("");
    expect(Array.from(got)).toEqual([
      0x0a, 0x04, 0x08, 0x01, 0x10, 0x01,
    ]);
  });

  it("encodes a Launch request with args and reads the id back from Response", () => {
    const req = encodeClientMessageRequestLaunch(0x2a, "screencast", ["--scale=1", "--fps=30"], true, 5000);
    // Sanity: not empty, starts with ClientMessage.request tag (field 2, wire 2) = 0x12.
    expect(req[0]).toBe(0x12);
    // Server echoes id in Response. Build a ServerMessage{response=Response{id=42, code=0}}.
    const resp = new Uint8Array([
      0x12, 0x04,                   // ServerMessage.response len=4
      0x08, 0x2a,                   //   Response.id = 42
      0x10, 0x00,                   //   Response.code = 0 (would be omitted by proto3; here for clarity)
    ]);
    const parsed = decodeServerMessage(resp);
    expect(parsed.response).toEqual({ id: 42, code: 0, message: "" });
  });

  it("decodes a Welcome inside ServerMessage", () => {
    // ServerMessage{welcome=Welcome{protocol=1, version="1.2.3", interface=0}}
    const bytes = new Uint8Array([
      0x0a, 0x0b,                                     // ServerMessage.welcome len=11
      0x08, 0x01,                                     //   Welcome.protocol = 1
      0x12, 0x05, 0x31, 0x2e, 0x32, 0x2e, 0x33,       //   Welcome.version = "1.2.3"
      0x18, 0x00,                                     //   Welcome.interface = 0 (kept for visibility)
    ]);
    const parsed = decodeServerMessage(bytes);
    expect(parsed.welcome?.version).toBe("1.2.3");
    expect(parsed.welcome?.protocol).toBe(1);
  });

  it("round-trips a frame", () => {
    const payload = encodeClientMessageHello("eyepiece-pc web 0.1");
    const frame = buildFrame(payload);
    const taken = takeFrame(frame);
    expect(taken).not.toBeNull();
    expect(taken!.consumed).toBe(frame.length);
    expect(Array.from(taken!.payload)).toEqual(Array.from(payload));
  });

  it("returns null when a frame is incomplete", () => {
    const frame = buildFrame(encodeClientMessageHello("x"));
    expect(takeFrame(frame.subarray(0, 4))).toBeNull();
    expect(takeFrame(frame.subarray(0, frame.length - 1))).toBeNull();
  });

  it("rejects a frame with a bad magic", () => {
    const bad = buildFrame(encodeClientMessageHello("x"));
    bad[0] = 0x55;
    expect(() => takeFrame(bad)).toThrow(/bad control frame/);
  });
});
