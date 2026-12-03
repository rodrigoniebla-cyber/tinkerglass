<script lang="ts">
  // First-time install wizard. redesign.md §1 states the state machine:
  // Welcome → PlugIn → EnableUSBMode → InstallMods → WiFiOptional → Complete.
  // PlugIn uses the shared WebUSB store (no /api/usb/status polling); InstallMods
  // picks a local .zip bundle and runs host/core install() over WebAdbDevice.
  import { gogglesState, probeGoggles, connectGoggles } from "$lib/stores/goggles.svelte";
  import { pushToast } from "$lib/stores/toasts.svelte";
  import { WebAdbDevice } from "$lib/webadb";
  import { readBundle } from "../../../../../core/src/bundle.ts";
  import { defaultSelection } from "../../../../../core/src/plan.ts";
  import { firmwareInfo } from "../../../../../core/src/contract.ts";
  import { install } from "../../../../../core/src/install.ts";

  type Step = "Welcome" | "PlugIn" | "EnableUSBMode" | "InstallMods" | "WiFiOptional" | "Complete";

  const STEPS: readonly Step[] = [
    "Welcome", "PlugIn", "EnableUSBMode", "InstallMods", "WiFiOptional", "Complete",
  ];

  let step: Step = $state("Welcome");
  let usbError: string | null = $state(null);
  let skipEnabled = $state(false);
  let elapsedMs = $state(0);
  let timer: ReturnType<typeof setInterval> | null = null;
  let completeStatus: "idle" | "ok" | "fail" = $state("idle");
  let completeMessage = $state("");

  let installError: string | null = $state(null);
  let installLog: string[] = $state([]);
  let installStep: string | null = $state(null);
  let installProgress = $state(0);
  let installing = $state(false);

  let plugInStarted = false;

  function advance() {
    const i = STEPS.indexOf(step);
    if (i < STEPS.length - 1) step = STEPS[i + 1];
  }

  function startPlugInTimer() {
    elapsedMs = 0;
    skipEnabled = false;
    if (timer) clearInterval(timer);
    timer = setInterval(() => {
      elapsedMs += 1000;
      if (elapsedMs >= 10000 && timer) {
        clearInterval(timer);
        timer = null;
        skipEnabled = true;
      }
    }, 1000);
  }

  function stopPlugInTimer() {
    if (timer) { clearInterval(timer); timer = null; }
  }

  $effect(() => {
    if (step === "PlugIn") {
      if (!plugInStarted) {
        plugInStarted = true;
        void probeGoggles();
        startPlugInTimer();
      }
    } else {
      plugInStarted = false;
      stopPlugInTimer();
    }
  });

  $effect(() => {
    if (gogglesState.state === "connected" && step === "PlugIn") advance();
  });

  async function connectDevice() {
    usbError = null;
    try {
      await connectGoggles();
    } catch (e) {
      usbError = e instanceof Error ? e.message : String(e);
    }
  }

  function skip() {
    stopPlugInTimer();
    plugInStarted = false;
    skipEnabled = false;
    advance();
  }

  function pushLog(msg: string) {
    installLog = [...installLog, msg].slice(-8);
  }

  async function pickFile(): Promise<File> {
    type PickerFn = (opts: unknown) => Promise<FileSystemFileHandle[]>;
    const w = window as unknown as { showOpenFilePicker?: PickerFn };
    if (typeof w.showOpenFilePicker === "function") {
      try {
        const handles = await w.showOpenFilePicker({
          types: [{ description: "ZIP bundle", accept: { "application/zip": [".zip"] } }],
          multiple: false,
        });
        return await handles[0].getFile();
      } catch { /* user cancelled — fall through to legacy picker */ }
    }
    return await new Promise<File>((resolve, reject) => {
      const input = document.createElement("input");
      input.type = "file";
      input.accept = ".zip";
      input.onchange = () => {
        const f = input.files?.[0];
        if (f) resolve(f); else reject(new Error("no file selected"));
      };
      input.click();
    });
  }

  async function pickAndInstall() {
    installError = null;
    installLog = [];
    installStep = null;
    installProgress = 0;
    installing = true;
    let dev: WebAdbDevice | null = null;
    try {
      const file = await pickFile();
      pushLog(`picked ${file.name} (${file.size} bytes)`);
      const buf = new Uint8Array(await file.arrayBuffer());
      const bundle = await readBundle(buf, "local");
      pushLog(`bundle ${bundle.meta.version} verified; ${bundle.meta.mods.length} mods`);
      dev = await WebAdbDevice.connect(true);
      pushLog(`connected: ${dev.label}`);
      const sel = { mods: defaultSelection(bundle), bootStart: false };
      const fw = firmwareInfo(null);
      await install(dev, bundle, sel, {
        firmware: fw,
        target: "ram",
        log: pushLog,
        step: (s) => { installStep = s; },
        progress: (d, t) => { installProgress = t ? Math.floor((d / t) * 100) : 0; },
        client: "install wizard",
      });
      pushToast("Mods installed (RAM)", "ok");
      advance();
    } catch (e) {
      installError = e instanceof Error ? e.message : String(e);
    } finally {
      if (dev) { try { await dev.close(); } catch { /* ignore */ } }
      installing = false;
    }
  }

  async function finish() {
    completeStatus = "idle";
    completeMessage = "";
    try {
      const res = await fetch("/api/onboarding/complete", { method: "POST" });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      completeStatus = "ok";
      completeMessage = "Onboarding complete.";
    } catch (e) {
      completeStatus = "fail";
      completeMessage = e instanceof Error ? e.message : String(e);
    }
  }
</script>

<div class="wizard">
  <nav class="stepper" aria-label="Setup steps">
    {#each STEPS as s, i (s)}
      <span class="step" class:current={step === s}>{s}</span>
      {#if i < STEPS.length - 1}<span class="sep" aria-hidden="true">›</span>{/if}
    {/each}
  </nav>

  <main class="panel">
    {#if step === "Welcome"}
      <section>
        <h1>Welcome</h1>
        <p>Set up your goggles and install mods. Plug the device in over USB to begin.</p>
        <button type="button" onclick={advance}>Next</button>
      </section>
    {:else if step === "PlugIn"}
      <section>
        <h1>Plug in your goggles</h1>
        <p>Waiting for the device over WebUSB (VID 11427 / PID 32)…</p>
        {#if gogglesState.state === "connected"}
          <p class="ok">Connected ({gogglesState.label ?? "goggles"}). Proceeding…</p>
        {:else if usbError}
          <p class="err-text">{usbError}</p>
        {/if}
        <div class="actions">
          {#if gogglesState.state !== "connected"}
            <button type="button" onclick={connectDevice}>Connect device</button>
          {/if}
          {#if skipEnabled}
            <button type="button" class="link" onclick={skip}>Skip for now</button>
          {/if}
        </div>
      </section>
    {:else if step === "EnableUSBMode"}
      <section>
        <h1>Enable tinkerglass USB mode</h1>
        <p>Switch the goggles into tinkerglass USB mode, then continue. (A real install arms the switch automatically.)</p>
        <button type="button" onclick={advance}>Next</button>
      </section>
    {:else if step === "InstallMods"}
      <section>
        <h1>Install mods</h1>
        <p>Pick a mod bundle (.zip) and install it into RAM for a dry run. Marketplace installs are live under /marketplace.</p>
        <div class="file-input-row">
          <button type="button" disabled={installing} onclick={pickAndInstall}>
            {installing ? "Installing…" : "Pick a bundle"}
          </button>
          {#if installStep}<span class="step-badge">step: {installStep} · {installProgress}%</span>{/if}
        </div>
        {#if installing || installLog.length > 0}
          <div class="progress-bar"><div class="progress-bar-fill" style="width: {installProgress}%"></div></div>
          <div class="log-mini">{installLog.join("\n")}</div>
        {/if}
        {#if installError}
          <p class="err-text">{installError}</p>
        {/if}
        <div class="actions">
          <button type="button" class="link" disabled={installing} onclick={skip}>Skip</button>
        </div>
      </section>
    {:else if step === "WiFiOptional"}
      <section>
        <h1>WiFi (optional)</h1>
        <p>Connect the goggles to a wireless network, or skip this step for now.</p>
        <div class="actions">
          <a href="/settings/wifi" class="btn-link">Set up WiFi</a>
          <button type="button" class="link" onclick={advance}>Skip</button>
        </div>
      </section>
    {:else if step === "Complete"}
      <section>
        <h1>All set</h1>
        {#if completeStatus === "idle"}
          <p>Save the onboarding state to finish.</p>
          <button type="button" onclick={finish}>Complete setup</button>
        {:else if completeStatus === "ok"}
          <p class="ok">{completeMessage}</p>
        {:else}
          <p class="err-text">Save failed: {completeMessage}</p>
          <button type="button" onclick={finish}>Retry</button>
        {/if}
      </section>
    {/if}
  </main>
</div>

<style>
  .wizard {
    max-width: 640px;
    margin: 0 auto;
    padding: 24px;
    font-family: system-ui, sans-serif;
    color: #111;
  }
  .stepper {
    display: flex;
    gap: 6px;
    margin-bottom: 32px;
    font-size: 0.85rem;
    color: #777;
    flex-wrap: wrap;
    align-items: center;
  }
  .step { padding: 3px 8px; border-radius: 4px; }
  .step.current { color: #111; font-weight: 600; background: #eef; }
  .sep { color: #ccc; }
  .panel {
    border: 1px solid #ddd;
    border-radius: 8px;
    padding: 24px;
    background: #fff;
    min-height: 200px;
  }
  h1 { font-size: 1.25rem; margin: 0 0 12px 0; }
  p { margin: 0 0 12px 0; line-height: 1.5; }
  .actions { display: flex; gap: 8px; align-items: center; margin-top: 10px; flex-wrap: wrap; }
  button {
    padding: 8px 16px;
    font-size: 0.95rem;
    cursor: pointer;
    border: 1px solid #999;
    border-radius: 6px;
    background: #fff;
    font-family: inherit;
  }
  button:hover { background: #f5f5f5; }
  button:disabled { opacity: 0.5; cursor: not-allowed; }
  button.link {
    border: none;
    background: transparent;
    color: #1a73e8;
    text-decoration: underline;
    padding: 0;
    font-size: inherit;
  }
  .btn-link {
    display: inline-block;
    padding: 8px 16px;
    font-size: 0.95rem;
    color: #fff;
    background: #0a66c2;
    border: 1px solid #0a66c2;
    border-radius: 6px;
    text-decoration: none;
  }
  .btn-link:hover { background: #084f99; }
  .ok { color: #0a7a2b; }
  .progress-bar {
    height: 6px;
    background: #eee;
    border-radius: 3px;
    overflow: hidden;
    margin: 8px 0;
  }
  .progress-bar-fill {
    height: 100%;
    background: #0a66c2;
    transition: width 180ms ease;
  }
  .log-mini {
    font-family: ui-monospace, monospace;
    font-size: 0.72rem;
    color: #444;
    background: #f5f5f5;
    padding: 6px 8px;
    border-radius: 4px;
    max-height: 120px;
    overflow-y: auto;
    white-space: pre-wrap;
    margin: 8px 0;
  }
  .file-input-row {
    display: flex;
    gap: 8px;
    align-items: center;
    margin: 8px 0;
    flex-wrap: wrap;
  }
  .step-badge {
    font-size: 0.78rem;
    color: #333;
    background: #f1f1f1;
    padding: 2px 8px;
    border-radius: 4px;
  }
  .err-text { color: #a00; margin-top: 8px; font-size: 0.85rem; }
</style>
