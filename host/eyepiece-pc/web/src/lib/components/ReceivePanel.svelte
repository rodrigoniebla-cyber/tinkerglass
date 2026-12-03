<script lang="ts">
  // Receive: show the goggles' screen here. The sending direction (this tab's
  // peer) is PC Display, provided by the rest of eyepiece-pc; both share the
  // tinkerglass video USB interface and cannot run at the same time.
  //
  // This panel claims only the video interface through WebUSB. The control
  // interfaces (tinkerglass control 0 / 1) are claimed by macOS's kernel USB
  // driver and Chromium's WebUSB cannot detach them, so we cannot send the
  // Launch request from the browser. Instead Start first asks eyepiece-pc's
  // Rust side (/api/launch-mod) to launch the Screen Cast bridge on the
  // goggles -- its nusb-backed ControlLink detaches the kernel claim and uses
  // control 1 the same way the pcdisplay launcher does. Once the bridge is
  // ready it holds the video interface; this panel then claims video from
  // WebUSB (which is kernel-free) and streams.
  //
  // Wire format: BGRA or MJPEG records (see mods/screencast/bridge/bridge.h).
  // MJPEG at scale=1 (1920x1080) q=75 sustains ~35 fps on hardware (3-encoder
  // pipeline on the goggles' spare A55 cores). BGRA at scale=1 is
  // bandwidth-capped on USB 2.0 and only useful for slower scales. Hardware
  // JPEG (Verisilicon ienc on /dev/ienc0) is the path to a stable 1080p60.
  import { onDestroy } from "svelte";
  import { launchGogglesMod } from "../rpc";
  import { ScreencastDecoder } from "../screencast-decoder";

  // DJI goggles USB vendor id; the tinkerglass video interface uses protocol 3.
  const DJI_VID = 0x2ca3;
  const VIDEO_PROTOCOL = 3;
  const MAX_RECORD = 16 * 1024 * 1024;
  // First record every session is INFO with body_len=24 → length prefix is
  // 4(tag)+24(body)=28=0x0000001C, followed by the "INFO" tag. Scan for this
  // magic on connect to skip stale bytes left in the FunctionFS IN endpoint
  // buffer from a previous session (clears a USB wedge without power-cycling).
  const INFO_MAGIC = new Uint8Array([0x00, 0x00, 0x00, 0x1c, 0x49, 0x4e, 0x46, 0x4f]);
  const MIN_DIM = 1;
  const MAX_DIM = 7680;

  const PIXFMT_BGRA = 1;
  const PIXFMT_H264 = 2;
  const PIXFMT_MJPEG = 3;

  let scale: 1 | 2 | 4 = $state(2);
  let fps = $state(30);
  let pixfmt = $state<"mjpeg" | "bgra" | "h264">("mjpeg");
  let quality = $state(75);
  let starting = $state(false);
  let running = $state(false);
  let note = $state("");
  let canvas: HTMLCanvasElement | undefined = $state();
  let info = $state<{ w: number; h: number; fps: number; pixfmt: number } | null>(null);
  let stats = $state<{ shownFps: number; mbps: number } | null>(null);

  let dev: USBDevice | null = null;
  let iface = -1;
  let epIn = -1, epOut = -1;
  let abort = false;
  let imageData: ImageData | null = null;
  let readerPromise: Promise<void> | null = null;
  let h264: ScreencastDecoder | null = null;

  /** H.264 path: WebCodecs hands back a VideoFrame; blit it and release it. */
  function drawVideoFrame(frame: VideoFrame): void {
    try {
      if (canvas) {
        // Resizing a canvas clears it, so only do it when the size changes.
        if (canvas.width !== frame.displayWidth || canvas.height !== frame.displayHeight) {
          canvas.width = frame.displayWidth;
          canvas.height = frame.displayHeight;
        }
        canvas.getContext("2d")?.drawImage(frame, 0, 0);
      }
    } finally {
      frame.close();
    }
  }

  function be32(bytes: Uint8Array, off: number): number {
    return ((bytes[off] << 24) | (bytes[off + 1] << 16) | (bytes[off + 2] << 8) | bytes[off + 3]) >>> 0;
  }
  function putBe32(dst: Uint8Array, off: number, v: number): void {
    dst[off] = (v >>> 24) & 0xff; dst[off + 1] = (v >>> 16) & 0xff;
    dst[off + 2] = (v >>> 8) & 0xff; dst[off + 3] = v & 0xff;
  }

  /** Pick the tinkerglass video interface (bInterfaceClass=0xff, protocol=3)
   *  and remember its bulk IN/OUT endpoints. */
  function pickVideoInterface(d: USBDevice): { iface: number; epIn: number; epOut: number } {
    const cfg = d.configuration;
    if (!cfg) throw new Error("the goggles have no active USB configuration");
    for (const it of cfg.interfaces) {
      for (const alt of it.alternates) {
        if (alt.interfaceClass !== 0xff || alt.interfaceProtocol !== VIDEO_PROTOCOL) continue;
        let ein = -1, eout = -1;
        for (const ep of alt.endpoints) {
          if (ep.type !== "bulk") continue;
          if (ep.direction === "in") ein = ep.endpointNumber;
          else eout = ep.endpointNumber;
        }
        if (ein >= 0 && eout >= 0) return { iface: it.interfaceNumber, epIn: ein, epOut: eout };
      }
    }
    throw new Error("the tinkerglass video interface is not present (goggles in DJI's USB mode?)");
  }

  async function sendRecord(tag: string, body: Uint8Array): Promise<void> {
    if (!dev) return;
    const payload = 4 + body.length;
    const buf = new Uint8Array(4 + payload);
    putBe32(buf, 0, payload);
    for (let i = 0; i < 4; i++) buf[4 + i] = tag.charCodeAt(i);
    buf.set(body, 8);
    await dev.transferOut(epOut, buf);
  }

  function draw(bgra: Uint8Array): void {
    if (!canvas || !info) return;
    if (!imageData || imageData.width !== info.w || imageData.height !== info.h) {
      imageData = new ImageData(info.w, info.h);
    }
    const src = bgra, dst = imageData.data;
    const n = info.w * info.h * 4;
    for (let i = 0; i < n; i += 4) {
      dst[i]     = src[i + 2];
      dst[i + 1] = src[i + 1];
      dst[i + 2] = src[i];
      dst[i + 3] = 255;
    }
    canvas.getContext("2d")?.putImageData(imageData, 0, 0);
  }

  /** MJPEG path: let the browser's native JPEG decoder (Chromium =>
   *  libjpeg-turbo on the same core) produce an ImageBitmap, then blit. */
  async function drawMjpeg(jpeg: Uint8Array): Promise<void> {
    if (!canvas || !info) return;
    try {
      // Blob's TS typing wants ArrayBufferView over ArrayBuffer (not SharedArrayBuffer);
      // a slice() of the Uint8Array returns one of those exact types.
      const blob = new Blob([jpeg.slice().buffer], { type: "image/jpeg" });
      const bmp = await createImageBitmap(blob);
      const ctx = canvas.getContext("2d");
      if (!ctx) { bmp.close?.(); return; }
      ctx.drawImage(bmp, 0, 0);
      bmp.close?.();
    } catch (e) {
      // One bad frame shouldn't nuke the whole session.
    }
  }

  function indexOfSubarray(hay: Uint8Array, needle: Uint8Array): number {
    const h = hay.length, n = needle.length;
    if (n === 0 || h < n) return -1;
    outer: for (let i = 0; i + n <= h; i++) {
      for (let j = 0; j < n; j++) if (hay[i + j] !== needle[j]) continue outer;
      return i;
    }
    return -1;
  }

  async function readLoop(): Promise<void> {
    if (!dev) return;
    let carry = new Uint8Array(0);
    let shown = 0, bytes = 0, last = performance.now();
    let synced = false;
    let skipped = 0;
    // Keep several bulk IN transfers in flight so the kernel URB pool stays
    // full and the device-side send() doesn't stall while we decode the frame
    // from the previous completion.
    const PIPELINE = 4;
    const READ_SIZE = 256 * 1024;
    const pump = (): Promise<USBInTransferResult> => dev!.transferIn(epIn, READ_SIZE);
    const inflight: Promise<USBInTransferResult>[] = [];
    for (let i = 0; i < PIPELINE; i++) inflight.push(pump());
    while (!abort) {
      let chunk: Uint8Array;
      try {
        const r = await inflight.shift()!;
        if (!abort) inflight.push(pump());
        if (r.status !== "ok" || !r.data) { note = `usb read: ${r.status}`; return; }
        chunk = new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength);
      } catch (e) { note = (e as Error).message; return; }
      if (!chunk.length) continue;
      const merged = new Uint8Array(carry.length + chunk.length);
      merged.set(carry, 0); merged.set(chunk, carry.length);
      carry = merged;
      // Discard any stale bytes left in the IN endpoint from a previous session
      // (power-cycle used to be the only clearer) by scanning for the INFO magic.
      while (!synced) {
        const i = indexOfSubarray(carry, INFO_MAGIC);
        if (i < 0) {
          const keep = Math.min(carry.length, INFO_MAGIC.length - 1);
          skipped += carry.length - keep;
          carry = carry.subarray(carry.length - keep);
          break;
        }
        if (carry.length < i + 4 + 28) {
          if (i > 0) { skipped += i; carry = carry.subarray(i); }
          break;
        }
        const w = be32(carry, i + 8), h = be32(carry, i + 12);
        if (w < MIN_DIM || w > MAX_DIM || h < MIN_DIM || h > MAX_DIM) {
          skipped += i + INFO_MAGIC.length;
          carry = carry.subarray(i + INFO_MAGIC.length);
          continue;
        }
        if (i > 0 || skipped > 0) {
          skipped += i;
          note = `sync: skipped ${skipped} stale bytes before INFO`;
        }
        carry = carry.subarray(i);
        synced = true;
      }
      if (!synced) continue;
      for (;;) {
        if (carry.length < 4) break;
        const len = be32(carry, 0);
        if (len < 4 || len > MAX_RECORD) { note = `bogus record length ${len}`; return; }
        if (carry.length < 4 + len) break;
        const body = carry.subarray(4, 4 + len);
        const tag = String.fromCharCode(body[0], body[1], body[2], body[3]);
        const payload = body.subarray(4);
        if (tag === "INFO" && payload.length >= 24) {
          const w = be32(payload, 0), h = be32(payload, 4);
          const fpsNum = be32(payload, 8), fpsDen = be32(payload, 12) || 1;
          const pf = be32(payload, 16);
          info = { w, h, fps: Math.round(fpsNum / fpsDen), pixfmt: pf };
          if (canvas) { canvas.width = w; canvas.height = h; }
        } else if (tag === "FRAM" && payload.length >= 12 && info) {
          const frame = payload.subarray(12);
          if (info.pixfmt === PIXFMT_H264) {
            // FRAM header: u64 pts_us, u32 flags (bit 0 = keyframe). Copy the AU:
            // the carry buffer is reused before the decoder reads it.
            const pts = Number(new DataView(payload.buffer, payload.byteOffset, 8).getBigUint64(0));
            const keyframe = (be32(payload, 8) & 1) === 1;
            h264?.push(new Uint8Array(frame), keyframe, pts);
            shown++; bytes += frame.length;
          } else if (info.pixfmt === PIXFMT_MJPEG) {
            // createImageBitmap is async; copy the frame bytes so the carry
            // buffer can advance while the decode happens.
            const copy = new Uint8Array(frame);
            void drawMjpeg(copy);
            shown++; bytes += frame.length;
          } else if (frame.length === info.w * info.h * 4) {
            draw(frame); shown++; bytes += frame.length;
          }
        } else if (tag === "DONE") {
          note = `goggles: ${new TextDecoder().decode(payload)}`;
          return;
        }
        carry = carry.subarray(4 + len);
      }
      const now = performance.now();
      if (now - last > 1000) {
        stats = { shownFps: shown * 1000 / (now - last), mbps: bytes * 8 / 1e6 };
        shown = 0; bytes = 0; last = now;
      }
    }
  }

  async function start() {
    note = ""; starting = true;
    try {
      if (!navigator.usb) throw new Error("this browser has no WebUSB (needs Chromium-based).");

      // Ask eyepiece-pc's Rust side to launch the Screen Cast bridge on the
      // goggles through its shared tinkerglass control link. The Launch
      // answer returns once the bridge wrote its `ready` file and is
      // serving the video interface.
      note = "launching Screen Cast on the goggles…";
      const args = [`--scale=${scale}`, `--fps=${fps}`, `--pixfmt=${pixfmt}`];
      if (pixfmt === "mjpeg") args.push(`--quality=${quality}`);
      await launchGogglesMod("screencast", args);
      note = "Screen Cast is running on the goggles; claiming the video interface…";

      // Prefer an already-granted device; otherwise ask for permission. The
      // video interface is kernel-free, so WebUSB can claim it.
      const granted = await navigator.usb.getDevices();
      dev = granted.find((d) => d.vendorId === DJI_VID) ?? null;
      if (!dev) dev = await navigator.usb.requestDevice({ filters: [{ vendorId: DJI_VID }] });
      if (!dev) throw new Error("no device chosen");
      if (!dev.opened) await dev.open();
      if (!dev.configuration) await dev.selectConfiguration(1);

      ({ iface, epIn, epOut } = pickVideoInterface(dev));
      await dev.claimInterface(iface);
      note = "";

      const hello = new Uint8Array(8);
      putBe32(hello, 0, 2);   // protocol version (v2 = MJPEG)
      putBe32(hello, 4, pixfmt === "mjpeg" ? PIXFMT_MJPEG : pixfmt === "h264" ? PIXFMT_H264 : PIXFMT_BGRA);
      h264 = pixfmt === "h264" ? new ScreencastDecoder(drawVideoFrame) : null;
      await sendRecord("HELO", hello);
      running = true;
      abort = false;
      readerPromise = readLoop().finally(() => (running = false));
    } catch (e) {
      note = e instanceof Error ? e.message : String(e);
      await stop();
    } finally {
      starting = false;
    }
  }

  async function stop() {
    abort = true;
    if (dev) { try { await sendRecord("QUIT", new Uint8Array(0)); } catch { /* */ } }
    if (readerPromise) { try { await readerPromise; } catch { /* */ } readerPromise = null; }
    if (dev && iface >= 0) { try { await dev.releaseInterface(iface); } catch { /* */ } }
    if (dev) { try { await dev.close(); } catch { /* */ } }
    h264?.close();
    h264 = null;
    dev = null; iface = -1;
    running = false;
    stats = null;
  }

  onDestroy(() => { void stop(); });
</script>

<section class="recv">
  <header>
    <h2>Receive the goggles' screen</h2>
    <p class="muted small">
      Live view of the goggles' own screen on this Mac, over USB.
      Click Start — the bridge on the goggles launches on its own. The send
      direction (this tab's peer, PC Display) can't run at the same time, so
      stop one before using the other.
    </p>
  </header>

  <div class="note small" role="note">
    MJPEG at 1920×1080 sustains ~35 fps on hardware (3-encoder pipeline on
    the spare A55 cores); 960×540 is faster and 480×270 is faster still.
    BGRA at 1920×1080 saturates USB 2.0 and is only useful at smaller sizes.
    Hardware JPEG (Verisilicon ienc) is the path to a stable 1080p60.
  </div>

  {#if !running}
    <div class="row">
      <label>Capture size
        <select bind:value={scale} disabled={starting}>
          <option value={1}>1920×1080</option>
          <option value={2}>960×540</option>
          <option value={4}>480×270 (fastest)</option>
        </select>
      </label>
      <label>fps
        <select bind:value={fps} disabled={starting}>
          <option value={5}>5</option><option value={10}>10</option>
          <option value={15}>15</option><option value={20}>20</option>
          <option value={30}>30</option><option value={60}>60</option>
        </select>
      </label>
      <label>format
        <select bind:value={pixfmt} disabled={starting}>
          <option value="mjpeg">MJPEG</option>
          <option value="bgra">BGRA (raw)</option>
          <option value="h264">H.264 (hardware)</option>
        </select>
      </label>
      {#if pixfmt === "mjpeg"}
      <label>quality
        <select bind:value={quality} disabled={starting}>
          <option value={60}>60</option><option value={75}>75</option>
          <option value={85}>85</option><option value={95}>95</option>
        </select>
      </label>
      {/if}
      <button class="primary" onclick={start} disabled={starting}>
        {starting ? "Starting…" : "Start"}
      </button>
    </div>
  {:else}
    <div class="row">
      <button onclick={stop}>Stop</button>
      {#if info}<span class="small mono">{info.w}×{info.h} target {info.fps} fps · {info.pixfmt === 3 ? "MJPEG" : info.pixfmt === 2 ? "H.264" : info.pixfmt === 1 ? "BGRA" : `pixfmt ${info.pixfmt}`}</span>{/if}
      {#if stats}<span class="small mono">· shown {stats.shownFps.toFixed(1)} fps · {stats.mbps.toFixed(1)} Mbit/s</span>{/if}
    </div>
  {/if}

  <canvas bind:this={canvas} class:hidden={!running} aria-label="Goggles screen"></canvas>

  {#if note}<p class="small muted">{note}</p>{/if}
</section>

<style>
  .recv { display: flex; flex-direction: column; gap: 12px; }
  header { display: flex; flex-direction: column; gap: 4px; }
  .row { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
  label { display: inline-flex; align-items: center; gap: 6px; }
  canvas { max-width: 100%; height: auto; border: 1px solid var(--line, #333); border-radius: 6px; background: #000; }
  .hidden { display: none; }
  .note { padding: 6px 10px; border-left: 3px solid var(--accent, #4aa); background: var(--bg-soft, rgba(0,0,0,0.04)); border-radius: 4px; }
  .muted { opacity: 0.75; }
  .small { font-size: 0.85rem; }
  .mono { font-family: ui-monospace, Menlo, Consolas, monospace; }
</style>
