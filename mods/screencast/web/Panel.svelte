<script module lang="ts">
  // ModCard reads this to drop config fields the panel already owns.
  export const handles = ["scale", "fps"];
</script>

<script lang="ts">
  // Screen Cast panel — the goggles' end of USB video. One place for both
  // directions, because they share the tinkerglass video interface and can't
  // run at the same time:
  //   • Receive  — goggles push BGRA to this page (what this mod does on-device)
  //   • Send     — this page pushes H.264/HEVC to the goggles (PC Display mod)
  // The Send tab lazy-loads mods/pcdisplay/web/Panel.svelte when first opened;
  // if that mod isn't installed we fall back to a hint.
  import { onDestroy, type Component } from "svelte";
  import { app } from "#web/app.svelte.ts";
  import Message from "#web/components/Message.svelte";
  import type { Manifest } from "#core/manifest.ts";
  import { device } from "#core/contract.ts";
  import { openInterface, type UsbInterface } from "#core/link.ts";

  const VIDEO_PROTOCOL = device.usb.protocols.video;    // 3
  const MAX_RECORD = 16 * 1024 * 1024;

  let direction: "recv" | "send" = $state("recv");
  // The Send tab holds pcdisplay's own Panel. Lazy so we don't pull in its
  // encoder/wire/stream bundles until the user asks for that direction.
  let sendPanel = $state<Component<{ manifest: Manifest }> | null>(null);
  let sendManifest = $state<Manifest | null>(null);
  let sendLoadError = $state<string>("");
  let sendLoaded = $state(false);

  // Keep installed mods in sync so we know whether PC Display is available.
  const pcdisplayInstalled = $derived(!!app.status?.mods?.some((m) => m.id === "pcdisplay"));

  async function openSend(): Promise<void> {
    direction = "send";
    if (sendLoaded) return;
    sendLoaded = true;
    try {
      const panels = import.meta.glob("../../pcdisplay/web/Panel.svelte");
      const key = Object.keys(panels)[0];
      if (!key) { sendLoadError = "The PC Display mod isn't in this build."; return; }
      const mod = (await panels[key]()) as { default: Component<{ manifest: Manifest }> };
      sendPanel = mod.default;
      const manifests = import.meta.glob("../../pcdisplay/mod.json", { import: "default" });
      const mk = Object.keys(manifests)[0];
      if (mk) sendManifest = (await manifests[mk]()) as Manifest;
    } catch (e) {
      sendLoadError = e instanceof Error ? e.message : String(e);
    }
  }

  // ---------------------------------------------------------------- Receive ---
  // (unchanged from v0.1 — WebUSB + canvas decode of BGRA)
  let scale: 1 | 2 | 4 = $state(2);
  let fps = $state(15);
  let running = $state(false);
  let starting = $state(false);
  let note = $state("");
  let canvas: HTMLCanvasElement | undefined = $state();
  let info = $state<{ w: number; h: number; fps: number } | null>(null);
  let stats = $state<{ shownFps: number; mbps: number } | null>(null);

  let abort = false;
  let pipe: UsbInterface | null = null;
  let imageData: ImageData | null = null;

  function be32(bytes: Uint8Array, off: number): number {
    return ((bytes[off] << 24) | (bytes[off + 1] << 16) | (bytes[off + 2] << 8) | bytes[off + 3]) >>> 0;
  }
  function putBe32(dst: Uint8Array, off: number, v: number): void {
    dst[off] = (v >>> 24) & 0xff; dst[off + 1] = (v >>> 16) & 0xff;
    dst[off + 2] = (v >>> 8) & 0xff; dst[off + 3] = v & 0xff;
  }

  async function sendRecord(tag: string, body: Uint8Array): Promise<void> {
    if (!pipe) return;
    const payload = 4 + body.length;
    const buf = new Uint8Array(4 + payload);
    putBe32(buf, 0, payload);
    for (let i = 0; i < 4; i++) buf[4 + i] = tag.charCodeAt(i);
    buf.set(body, 8);
    await pipe.send(buf);
  }

  function draw(bgra: Uint8Array): void {
    if (!canvas || !info) return;
    if (!imageData || imageData.width !== info.w || imageData.height !== info.h) {
      imageData = new ImageData(info.w, info.h);
    }
    const src = bgra;
    const dst = imageData.data;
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
    if (!pipe) return;
    let carry = new Uint8Array(0);
    let shown = 0, bytes = 0, lastReport = performance.now();
    while (!abort) {
      let chunk: Uint8Array;
      try { chunk = await pipe.recv(); }
      catch (e) { note = (e as Error).message; return; }
      if (!chunk.length) continue;
      const merged = new Uint8Array(carry.length + chunk.length);
      merged.set(carry, 0); merged.set(chunk, carry.length);
      carry = merged;
      for (;;) {
        if (carry.length < 4) break;
        const n = be32(carry, 0);
        if (n < 4 || n > MAX_RECORD) { note = `bogus record length ${n}`; return; }
        if (carry.length < 4 + n) break;
        const body = carry.subarray(4, 4 + n);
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
        carry = carry.subarray(4 + n);
      }
      const now = performance.now();
      if (now - lastReport > 1000) {
        stats = { shownFps: shown * 1000 / (now - lastReport), mbps: bytes * 8 / 1e6 };
        shown = 0; bytes = 0; lastReport = now;
      }
    }
  }

  async function start() {
    if (!app.usb || !app.link) { note = "connect first"; return; }
    starting = true; note = "";
    try {
      await app.link.launch({ entry: "screencast", args: [`--scale=${scale}`, `--fps=${fps}`] });
      await new Promise((r) => setTimeout(r, 400));
      pipe = await openInterface(app.usb, VIDEO_PROTOCOL, "video interface");
      const hello = new Uint8Array(8);
      putBe32(hello, 0, 1);   // version
      putBe32(hello, 4, 1);   // want_pixfmt: BGRA
      await sendRecord("HELO", hello);
      running = true;
      abort = false;
      await readLoop();
    } catch (e) {
      note = e instanceof Error ? e.message : String(e);
    } finally {
      await stop();
    }
  }

  async function stop() {
    abort = true;
    if (pipe) { try { await sendRecord("QUIT", new Uint8Array(0)); } catch { /* */ } }
    try { await pipe?.close(); } catch { /* */ }
    pipe = null;
    running = false;
    starting = false;
  }

  onDestroy(() => { void stop(); });
</script>

{#if app.usbStock}
<div class="stack tight">
  <div class="note warn small">
    <strong>The goggles are in DJI's USB mode.</strong>
    <span>Screen Cast needs the tinkerglass USB mode (a power-on start enters it by itself).</span>
  </div>
  <div><button class="primary" onclick={app.switchUsb} disabled={!!app.busy}>{app.busy === "Switching USB" ? "Switching…" : "Switch USB for PC apps"}</button></div>
</div>
{:else}
<div class="stack tight">
  <div class="tabs" role="tablist">
    <button role="tab" class:on={direction === "recv"} aria-selected={direction === "recv"} onclick={() => (direction = "recv")} disabled={running}>Goggles → this PC</button>
    <button role="tab" class:on={direction === "send"} aria-selected={direction === "send"} onclick={openSend} disabled={running}>This PC → goggles</button>
  </div>
  <p class="small muted">USB video is one pipe. Pick a direction — Receive mirrors the goggles' screen here; Send uses the goggles as a PC monitor.</p>

  {#if direction === "recv"}
    {#if !running}
      <div class="row small">
        <label>Capture size
          <select bind:value={scale} disabled={starting}>
            <option value={1}>1920×1080 (slow)</option>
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
      </div>
      <div><button class="primary" onclick={start} disabled={starting}>{starting ? "Starting…" : "Start cast"}</button></div>
    {:else}
      <div class="row">
        <button onclick={stop}>Stop</button>
        {#if info}<span class="small mono">{info.w}×{info.h} target {info.fps} fps</span>{/if}
      </div>
      {#if stats}
        <p class="small mono">shown {stats.shownFps.toFixed(1)} fps · {stats.mbps.toFixed(1)} Mbit/s</p>
      {/if}
    {/if}
    <canvas bind:this={canvas} class:hidden={!running} aria-label="Goggles screen"></canvas>
    {#if note}<div class="small muted"><Message text={note} /></div>{/if}
  {:else}
    {#if sendPanel && sendManifest}
      {@const Send = sendPanel}
      <Send manifest={sendManifest} />
    {:else if sendLoadError}
      <div class="note warn small">
        <strong>Couldn't load the PC Display panel.</strong>
        <span>{sendLoadError}</span>
        {#if !pcdisplayInstalled}<span>Install the PC Display mod and rebuild the app.</span>{/if}
      </div>
    {:else}
      <p class="small muted">Loading PC Display…</p>
    {/if}
  {/if}
</div>
{/if}

<style>
  .tight { gap: 8px; }
  label { display: inline-flex; gap: 6px; align-items: center; }
  .hidden { display: none; }
  canvas { max-width: 100%; height: auto; border: 1px solid var(--line, #333); border-radius: 6px; background: #000; }
  .tabs { display: inline-flex; gap: 4px; padding: 3px; border: 1px solid var(--line, #333); border-radius: 8px; background: var(--bg-soft, transparent); width: fit-content; }
  .tabs button { padding: 4px 10px; border-radius: 6px; background: transparent; border: 0; cursor: pointer; font: inherit; color: inherit; }
  .tabs button.on { background: var(--fg, #fff); color: var(--bg, #000); }
  .tabs button:disabled { opacity: 0.5; cursor: not-allowed; }
</style>
