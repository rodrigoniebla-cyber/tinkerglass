<script lang="ts">
  // Send (PC Display): launches the pcdisplay mod on the goggles so the host
  // screen is mirrored into them. redesign.md §3: Receive and Send share the
  // same tinkerglass video pipe, so only one runs at a time.
  import { pushToast } from "$lib/stores/toasts.svelte";
  import { launchGogglesMod } from "$lib/rpc";

  let encoder: "mjpeg" | "h264" = $state("mjpeg");
  let bitrate = $state(6);                 // Mbps, 1..20
  let resolution = $state("1920x1080");
  let scale: "1" | "2" | "4" = $state("1"); // contract/device.json screencap_scales
  let running = $state(false);
  let pid: number | null = $state(null);
  let starting = $state(false);

  async function start() {
    starting = true;
    try {
      const p = await launchGogglesMod("pcdisplay", [
        `--enc=${encoder}`,
        `--br=${bitrate}`,
        `--res=${resolution}`,
        `--scale=${scale}`,
      ]);
      pid = p;
      running = true;
      pushToast(`pcdisplay running (pid ${p})`, "ok");
    } catch (err) {
      pushToast((err as Error)?.message ?? String(err), "error");
    } finally {
      starting = false;
    }
  }

  function stop() {
    // No backend stop endpoint yet; stop is done from the goggles menu. The UI
    // reflects local intent so the user can re-Start with new settings.
    running = false;
    pid = null;
    pushToast("Stop requested. Close pcdisplay from the goggles menu to stop it.", "info");
  }

  function toggle(e: Event) {
    e.preventDefault();
    if (running) stop(); else void start();
  }
</script>

<div class="page">
  <div class="panel">
    <h1>Send to Goggles</h1>
    <p class="lead">Mirror this computer's screen into the goggles via the <code>pcdisplay</code> mod.</p>

    <form onsubmit={toggle}>
      <div class="row">
        <label for="enc">Encoder</label>
        <select id="enc" bind:value={encoder} disabled={running || starting}>
          <option value="mjpeg">MJPEG</option>
          <option value="h264">H.264</option>
        </select>
      </div>

      <div class="row">
        <label for="br">Bitrate</label>
        <input id="br" type="range" min="1" max="20" step="1" bind:value={bitrate} disabled={running || starting} />
        <span class="value">{bitrate} Mbps</span>
      </div>

      <div class="row">
        <label for="res">Resolution</label>
        <select id="res" bind:value={resolution} disabled={running || starting}>
          <option value="1920x1080">1920×1080</option>
          <option value="1280x720">1280×720</option>
          <option value="960x540">960×540</option>
        </select>
      </div>

      <div class="row">
        <label for="scale">Scale</label>
        <select id="scale" bind:value={scale} disabled={running || starting}>
          <option value="1">1 (full)</option>
          <option value="2">2 (half)</option>
          <option value="4">4 (quarter)</option>
        </select>
      </div>

      <div class="actions">
        <button type="submit" class="primary" disabled={starting}>
          {starting ? "Starting…" : running ? "Stop" : "Start"}
        </button>
        {#if pid !== null}
          <span class="pid">pid: {pid}</span>
        {/if}
      </div>
    </form>

    <p class="note">
      Receive and Send share the goggles' video pipe; they cannot run at the same time.
      <a href="/">Open Workspace (Receive)</a> · <a href="/settings">Settings</a>
    </p>
  </div>
</div>

<style>
  .page { font-family: system-ui, sans-serif; padding: 24px; color: #111; }
  .panel {
    background: #fff;
    padding: 24px;
    border-radius: 10px;
    border: 1px solid #e3e6e8;
    max-width: 560px;
    margin: 0 auto;
  }
  h1 { margin: 0 0 6px; font-size: 1.4rem; }
  .lead { margin: 0 0 18px; color: #4a4a4a; font-size: 0.95rem; }
  .row {
    display: grid;
    grid-template-columns: 110px 1fr auto;
    gap: 10px;
    align-items: center;
    margin: 10px 0;
  }
  label { font-size: 0.9rem; color: #333; }
  select, input[type="range"] { width: 100%; }
  .value { font-size: 0.8rem; color: #666; min-width: 60px; text-align: right; }
  .actions { display: flex; align-items: center; gap: 12px; margin-top: 20px; }
  .primary {
    background: #0a66c2;
    color: #fff;
    border: 0;
    padding: 9px 20px;
    border-radius: 6px;
    cursor: pointer;
    font-size: 0.95rem;
    font-family: inherit;
  }
  .primary:hover { background: #084f99; }
  .primary:disabled { background: #999; cursor: not-allowed; }
  .pid { font-family: ui-monospace, monospace; color: #0a66c2; font-size: 0.85rem; }
  .note {
    margin-top: 24px;
    padding-top: 14px;
    border-top: 1px solid #eee;
    font-size: 0.85rem;
    color: #555;
  }
  .note a { color: #0a66c2; text-decoration: none; }
  .note a:hover { text-decoration: underline; }
  code { background: #f1f1f1; padding: 1px 6px; border-radius: 3px; font-size: 0.85em; }
</style>
