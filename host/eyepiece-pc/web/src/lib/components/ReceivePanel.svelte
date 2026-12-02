<script lang="ts">
  // Receive: show the goggles' screen here. The sending direction (this tab's
  // peer) is PC Display, provided by the rest of eyepiece-pc; both share the
  // tinkerglass video USB interface and cannot run at the same time.
  //
  // This panel talks to the goggles' `screencast_bridge` directly through
  // WebUSB; it does not go through eyepiece-pc's own Rust RPC. The bridge is
  // the one shipped in the tinkerglass Screen Cast mod. For now the user
  // launches it from the goggles' More → Screen Cast (eyepiece-pc has no
  // launcher for it yet; a Rust-side auto-launch is the obvious next step).
  //
  // The pipe is BGRA records (see mods/screencast/bridge/bridge.h). BGRA over
  // USB 2.0 caps out around 480x270@30 or 960x540@15; hardware H.264 on the
  // goggles (tinkerglass v0.2) is the real path to 1080p/60.
  import { onDestroy } from "svelte";

  // DJI goggles USB vendor id; the tinkerglass video interface uses protocol 3.
  const DJI_VID = 0x2ca3;
  const VIDEO_PROTOCOL = 3;
  const MAX_RECORD = 16 * 1024 * 1024;

  let scale: 1 | 2 | 4 = $state(2);
  let fps = $state(15);
  let starting = $state(false);
  let running = $state(false);
  let note = $state("");
  let canvas: HTMLCanvasElement | undefined = $state();
  let info = $state<{ w: number; h: number; fps: number } | null>(null);
  let stats = $state<{ shownFps: number; mbps: number } | null>(null);

  let dev: USBDevice | null = null;
  let iface = -1;
  let epIn = -1, epOut = -1;
  let abort = false;
  let imageData: ImageData | null = null;
  let readerPromise: Promise<void> | null = null;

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

  async function readLoop(): Promise<void> {
    if (!dev) return;
    let carry = new Uint8Array(0);
    let shown = 0, bytes = 0, last = performance.now();
    while (!abort) {
      let chunk: Uint8Array;
      try {
        const r = await dev.transferIn(epIn, 1 << 20);
        if (r.status !== "ok" || !r.data) { note = `usb read: ${r.status}`; return; }
        chunk = new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength);
      } catch (e) { note = (e as Error).message; return; }
      if (!chunk.length) continue;
      const merged = new Uint8Array(carry.length + chunk.length);
      merged.set(carry, 0); merged.set(chunk, carry.length);
      carry = merged;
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
          info = { w, h, fps: Math.round(fpsNum / fpsDen) };
          if (canvas) { canvas.width = w; canvas.height = h; }
        } else if (tag === "FRAM" && payload.length >= 12 && info) {
          const frame = payload.subarray(12);
          if (frame.length === info.w * info.h * 4) { draw(frame); shown++; bytes += frame.length; }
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
      // Prefer an already-granted device; otherwise ask for permission.
      const granted = await navigator.usb.getDevices();
      dev = granted.find((d) => d.vendorId === DJI_VID) ?? null;
      if (!dev) dev = await navigator.usb.requestDevice({ filters: [{ vendorId: DJI_VID }] });
      if (!dev) throw new Error("no device chosen");
      if (!dev.opened) await dev.open();
      if (!dev.configuration) await dev.selectConfiguration(1);
      ({ iface, epIn, epOut } = pickVideoInterface(dev));
      await dev.claimInterface(iface);

      const hello = new Uint8Array(8);
      putBe32(hello, 0, 1);   // protocol version
      putBe32(hello, 4, 1);   // want_pixfmt: BGRA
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
      Start <strong>More → Screen Cast</strong> on the goggles first, then click Start below.
      The send direction (this tab's peer, PC Display) can't run at the same time — stop one before using the other.
    </p>
  </header>

  <div class="note small" role="note">
    BGRA v0.1 path. Over USB 2.0 that caps near 480×270@30 or 960×540@15.
    Higher resolution and frame rate need hardware H.264 on the goggles (tinkerglass v0.2).
  </div>

  {#if !running}
    <div class="row">
      <label>Capture size
        <select bind:value={scale} disabled={starting}>
          <option value={1}>1920×1080 (saturates USB)</option>
          <option value={2}>960×540</option>
          <option value={4}>480×270 (fastest)</option>
        </select>
      </label>
      <label>fps
        <select bind:value={fps} disabled={starting}>
          <option value={5}>5</option><option value={10}>10</option>
          <option value={15}>15</option><option value={20}>20</option><option value={30}>30</option>
        </select>
      </label>
      <button class="primary" onclick={start} disabled={starting}>
        {starting ? "Starting…" : "Start"}
      </button>
    </div>
  {:else}
    <div class="row">
      <button onclick={stop}>Stop</button>
      {#if info}<span class="small mono">{info.w}×{info.h} target {info.fps} fps</span>{/if}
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
