<script lang="ts">
  type WifiState = "UNKNOWN" | "DISABLED" | "SCANNING" | "ASSOCIATING" | "ASSOCIATED" | "GOT_IP" | "FAILED";

  interface WifiStatusResp {
    state: WifiState;
    ssid?: string;
    ip?: string;
    error?: string;
  }

  let ssid: string = $state("");
  // Deliberately NOT $state: we don't want the PSK to live in the reactive
  // graph (debug tooling, serialization) any longer than it has to.
  let psk: string = "";
  let hidden: boolean = $state(false);
  let country: string = $state("");

  let submitStatus: "idle" | "submitting" | "ok" | "error" = $state("idle");
  let submitError: string | null = $state(null);
  let wifiStatus: WifiStatusResp | null = $state(null);
  let polling: boolean = $state(false);
  let countryWarningShown: boolean = $state(false);

  let ssidErr: string | null = $state(null);
  let pskErr: string | null = $state(null);
  let countryErr: string | null = $state(null);

  function validate(): boolean {
    ssidErr = null;
    pskErr = null;
    countryErr = null;
    let ok = true;
    if (!ssid || ssid.length < 1 || ssid.length > 32) {
      ssidErr = "SSID must be 1–32 characters.";
      ok = false;
    }
    if (psk.length !== 0 && (psk.length < 8 || psk.length > 63)) {
      pskErr = "Passphrase must be empty or 8–63 characters.";
      ok = false;
    }
    if (!country || !/^[A-Z]{2}$/.test(country)) {
      countryErr = "Country code must be exactly 2 uppercase letters.";
      ok = false;
    }
    return ok;
  }

  async function onSubmit(e: SubmitEvent): Promise<void> {
    e.preventDefault();
    if (!validate()) return;
    submitStatus = "submitting";
    submitError = null;
    try {
      const res = await fetch("/api/wifi/configure", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ ssid, psk, hidden, country_code: country }),
      });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      submitStatus = "ok";
      polling = true;
      psk = "";
      const pskEl = document.getElementById("psk") as HTMLInputElement | null;
      if (pskEl) pskEl.value = "";
    } catch (err) {
      submitError = err instanceof Error ? err.message : String(err);
      submitStatus = "error";
    }
  }

  $effect(() => {
    if (!polling) return;
    async function poll(): Promise<void> {
      try {
        const res = await fetch("/api/wifi/status");
        if (!res.ok) throw new Error(`HTTP ${res.status}`);
        wifiStatus = (await res.json()) as WifiStatusResp;
        if (wifiStatus.state === "FAILED" || wifiStatus.state === "GOT_IP") polling = false;
      } catch (err) {
        wifiStatus = { state: "FAILED", error: err instanceof Error ? err.message : String(err) };
        polling = false;
      }
    }
    void poll();
    const interval = setInterval(() => { void poll(); }, 2000);
    return () => clearInterval(interval);
  });

  async function disconnect(): Promise<void> {
    polling = false;
    wifiStatus = null;
    try { await fetch("/api/wifi/disconnect", { method: "POST" }); } catch { /* noop */ }
  }

  function onCountryFocus(): void {
    countryWarningShown = true;
  }

  function onPskInput(e: Event): void {
    psk = (e.currentTarget as HTMLInputElement).value;
    pskErr = null;
  }
</script>

<div class="panel">
  <h1>WiFi</h1>
  <p class="muted">Configure the goggles' wireless network.</p>

  <form onsubmit={onSubmit}>
    <div class="field">
      <label for="ssid">SSID</label>
      <input
        id="ssid"
        type="text"
        bind:value={ssid}
        oninput={() => { ssidErr = null; }}
        placeholder="Network name"
        maxlength={32}
      />
      {#if ssidErr}<p class="err">{ssidErr}</p>{/if}
    </div>

    <div class="field">
      <label for="psk">Passphrase</label>
      <input
        id="psk"
        type="password"
        oninput={onPskInput}
        placeholder="Leave empty for an open network"
        maxlength={63}
        autocomplete="off"
      />
      <p class="hint">0 characters = open network; otherwise 8–63 characters.</p>
      {#if pskErr}<p class="err">{pskErr}</p>{/if}
    </div>

    <div class="field">
      <label class="checkbox">
        <input type="checkbox" bind:checked={hidden} />
        Hidden network
      </label>
    </div>

    <div class="field">
      <label for="country">Country code</label>
      <input
        id="country"
        type="text"
        bind:value={country}
        onfocus={onCountryFocus}
        oninput={() => { countryErr = null; }}
        maxlength={2}
        placeholder="US"
      />
      <p class="hint">
        Exactly 2 uppercase letters. You're responsible for choosing one that
        matches where the goggles physically are.
      </p>
      {#if countryWarningShown}
        <p class="warn">
          Regulatory notice: enabling an RF transmitter without a matching
          country code may violate local rules.
        </p>
      {/if}
      {#if countryErr}<p class="err">{countryErr}</p>{/if}
    </div>

    <div class="actions">
      <button type="button" onclick={disconnect} disabled={submitStatus === "submitting"}>Disconnect</button>
      <button type="submit" disabled={submitStatus === "submitting"}>
        {submitStatus === "submitting" ? "Configuring…" : "Configure WiFi"}
      </button>
    </div>

    {#if submitError}<p class="err">{submitError}</p>{/if}
    {#if submitStatus === "ok"}<p class="ok">Configuration sent.</p>{/if}
  </form>

  {#if wifiStatus}
    <div class="status">
      <p class="state">
        {wifiStatus.state}{#if wifiStatus.state === "GOT_IP" && wifiStatus.ip} — {wifiStatus.ip}{/if}
      </p>
      {#if wifiStatus.ssid}<p class="meta">SSID: {wifiStatus.ssid}</p>{/if}
      {#if wifiStatus.state === "FAILED" && wifiStatus.error}
        <p class="err">Error: {wifiStatus.error}</p>
      {/if}
    </div>
  {/if}
</div>

<style>
  .panel {
    max-width: 640px;
    margin: 24px auto;
    padding: 24px;
    font-family: system-ui, sans-serif;
    color: #111;
    border: 1px solid #ddd;
    border-radius: 8px;
    background: #fff;
  }
  h1 { font-size: 1.25rem; margin: 0 0 8px 0; }
  p { margin: 0 0 12px 0; line-height: 1.5; }
  .muted { color: #666; font-size: 0.9rem; }
  .field { margin-bottom: 16px; }
  label { display: block; font-size: 0.9rem; color: #111; margin-bottom: 6px; }
  .checkbox { display: flex; align-items: center; gap: 8px; font-size: 0.95rem; cursor: pointer; margin-bottom: 0; }
  .checkbox input { margin: 0; }
  input[type="text"], input[type="password"] {
    padding: 6px 10px;
    font-size: 1rem;
    border: 1px solid #ccc;
    border-radius: 6px;
    width: 100%;
    box-sizing: border-box;
    font-family: inherit;
  }
  .hint { color: #666; font-size: 0.8rem; margin: 4px 0 0 0; }
  .warn { color: #a05100; font-size: 0.8rem; margin: 4px 0 0 0; }
  .err { color: #900; font-size: 0.85rem; margin: 4px 0 0 0; }
  .ok { color: #0a7a2b; font-size: 0.9rem; }
  .actions { display: flex; gap: 8px; margin-top: 8px; }
  button {
    padding: 8px 16px;
    font-size: 0.95rem;
    cursor: pointer;
    border: 1px solid #999;
    border-radius: 6px;
    background: #fff;
    font-family: inherit;
  }
  button:hover:not(:disabled) { background: #f5f5f5; }
  button:disabled { opacity: 0.6; cursor: not-allowed; }
  .status { margin-top: 20px; padding: 12px; border: 1px solid #ddd; border-radius: 8px; background: #fafafa; }
  .state { font-weight: 600; margin: 0 0 4px 0; }
  .meta { color: #666; font-size: 0.85rem; margin: 0; }
</style>
