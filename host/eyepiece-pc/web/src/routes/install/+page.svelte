<script lang="ts">
  type Step = "Welcome" | "PlugIn" | "EnableUSBMode" | "InstallMods" | "WiFiOptional" | "Complete";

  const STEPS: readonly Step[] = [
    "Welcome",
    "PlugIn",
    "EnableUSBMode",
    "InstallMods",
    "WiFiOptional",
    "Complete",
  ];

  let step: Step = $state("Welcome");
  let usbError: string | null = $state(null);
  let skipEnabled = $state(false);
  let timer: ReturnType<typeof setInterval> | null = null;
  let elapsedMs = $state(0);
  let completeStatus: "idle" | "ok" | "fail" = $state("idle");
  let completeMessage = $state("");

  function advance() {
    const i = STEPS.indexOf(step);
    if (i < STEPS.length - 1) step = STEPS[i + 1];
  }

  function stopPoll() {
    if (timer) {
      clearInterval(timer);
      timer = null;
    }
  }

  async function pollUsb() {
    usbError = null;
    try {
      const res = await fetch("/api/usb/status");
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const data = (await res.json()) as { present?: boolean };
      if (data.present === true) {
        stopPoll();
        skipEnabled = false;
        advance();
      }
    } catch (e) {
      usbError = e instanceof Error ? e.message : String(e);
    }
  }

  function startPoll() {
    stopPoll();
    elapsedMs = 0;
    skipEnabled = false;
    pollUsb();
    timer = setInterval(() => {
      elapsedMs += 1000;
      if (elapsedMs >= 10000) {
        stopPoll();
        skipEnabled = true;
      } else {
        pollUsb();
      }
    }, 1000);
  }

  $effect(() => {
    if (step === "PlugIn") {
      startPoll();
    } else {
      stopPoll();
    }
    return () => stopPoll();
  });

  function skip() {
    stopPoll();
    skipEnabled = false;
    advance();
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
    {#each STEPS as s, i}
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
        <p>Waiting for the device (VID 11427 / PID 32)…</p>
        {#if usbError}
          <p class="hint">Status endpoint error: {usbError}</p>
        {/if}
        {#if skipEnabled}
          <p class="skip">
            Still not detected after 10 s.
            <button type="button" class="link" onclick={skip}>Skip</button>
          </p>
        {/if}
      </section>
    {:else if step === "EnableUSBMode"}
      <section>
        <h1>Enable tinkerglass USB mode</h1>
        <p>Switch the goggles into tinkerglass USB mode, then continue.</p>
        <button type="button" onclick={advance}>Next</button>
      </section>
    {:else if step === "InstallMods"}
      <section>
        <h1>Install mods</h1>
        <p>Pick mods from the Marketplace or push a local bundle; this step is stubbed and will be wired next.</p>
        <button type="button" onclick={advance}>Next</button>
      </section>
    {:else if step === "WiFiOptional"}
      <section>
        <h1>WiFi (optional)</h1>
        <p>Connect the goggles to a wireless network, or skip this step for now.</p>
        <div class="actions">
          <button type="button" onclick={advance}>Set up WiFi</button>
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
          <p class="err">Save failed: {completeMessage}</p>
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
  .step {
    padding: 3px 8px;
    border-radius: 4px;
  }
  .step.current {
    color: #111;
    font-weight: 600;
    background: #eef;
  }
  .sep {
    color: #ccc;
  }
  .panel {
    border: 1px solid #ddd;
    border-radius: 8px;
    padding: 24px;
    background: #fff;
    min-height: 200px;
  }
  h1 {
    font-size: 1.25rem;
    margin: 0 0 12px 0;
  }
  p {
    margin: 0 0 12px 0;
    line-height: 1.5;
  }
  .hint {
    font-size: 0.85rem;
    color: #900;
  }
  .skip {
    margin-top: 12px;
  }
  .actions {
    display: flex;
    gap: 8px;
    align-items: center;
  }
  button {
    padding: 8px 16px;
    font-size: 0.95rem;
    cursor: pointer;
    border: 1px solid #999;
    border-radius: 6px;
    background: #fff;
    font-family: inherit;
  }
  button:hover {
    background: #f5f5f5;
  }
  button.link {
    border: none;
    background: transparent;
    color: #1a73e8;
    text-decoration: underline;
    padding: 0;
    font-size: inherit;
  }
  .ok {
    color: #0a7a2b;
  }
  .err {
    color: #900;
  }
</style>
