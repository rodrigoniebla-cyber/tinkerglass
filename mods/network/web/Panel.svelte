<script module lang="ts">
  import { FIELDS } from "./settings.ts";
  /** The settings this panel shows itself; the mod card's form leaves them out. */
  export const handles: string[] = [...FIELDS];
</script>

<script lang="ts">
  // Each field is saved on its own once it passes the program's check (settings.ts); all are live.
  import { app } from "#web/app.svelte.ts";
  import Icon from "#web/components/Icon.svelte";
  import { AP_ADDRESS, DEFAULTS, fromConfig, invalid, LIMITS, pskState, toConfig, type Field, type Network } from "./settings.ts";

  let stored = $state<Record<string, string>>({});
  /** Text being typed that is not saved (yet, or because the check refuses it). */
  let typed = $state<Partial<Record<Field, string>>>({});
  /** Fields left with text the check refuses: their error shows, also while typing on. */
  let refused = $state<Partial<Record<Field, true>>>({});
  let showPsk = $state(false);

  const n = $derived(fromConfig(stored));
  const psk = $derived(pskState(n.psk));
  const locked = $derived(!app.g || (!!app.busy && !app.finalCheck));
  const channels = Array.from({ length: LIMITS.channelMax - LIMITS.channelMin + 1 }, (_, i) => LIMITS.channelMin + i);

  // read again when the settings changed anywhere (the goggles' settings app too)
  $effect(() => {
    const g = app.g;
    void app.configTick;
    void app.status;
    if (!g) return;
    g.getConfig("network").then((c) => { stored = c; }, () => {});
  });

  const shown = (f: Field) => typed[f] ?? String(n[f]);
  const error = (f: Field) => (refused[f] && typed[f] !== undefined ? invalid(f, typed[f]) : null);

  async function save(f: Field, v: Network[Field]) {
    const values = toConfig({ [f]: v });
    await app.setConfig("network", values);
    if (app.error) return;
    stored = { ...stored, ...values };
    delete typed[f];
    delete refused[f];
  }
  /** A text field: saved when it is left with text that passes the check, else kept with the reason. */
  function typing(f: "ssid" | "psk", v: string, left: boolean) {
    typed[f] = v;
    if (!left) return;
    if (invalid(f, v)) refused[f] = true;
    else void save(f, v);
  }
</script>

<section class="stack net" aria-labelledby="network-settings">
  <h4 id="network-settings">Network</h4>
  <label class="small field mode">Mode
    <select id="network-mode" value={n.mode} disabled={locked} onchange={(e) => save("mode", e.currentTarget.value as Network["mode"])}>
      <option value="off">Off: nothing is brought up</option>
      <option value="ap">Wi-Fi hotspot: the goggles host a network</option>
      <option value="join">Wi-Fi join: the goggles join your network</option>
    </select>
  </label>

  {#if n.mode === "off"}
    <p class="small muted">More → Network on the goggles brings up nothing while the mode is off, and Screen Cast streams over USB only. Choose a hotspot or join to use Wi-Fi.</p>
  {:else}
    {#if n.mode === "ap" && psk === "default"}
      <div class="note warn small" role="alert">
        <Icon name="alert" size={18} />
        <strong>The hotspot password is the public default, <code>{DEFAULTS.psk}</code>.</strong>
        <span>Anyone nearby who knows it (it is in the README) can join the hotspot. Set your own below.</span>
      </div>
    {:else if psk === "open"}
      <div class="note warn small" role="alert">
        <Icon name="alert" size={18} />
        <strong>No password: {n.mode === "ap" ? "an open hotspot" : "an open network"}.</strong>
        <span>Anyone in range can join it.</span>
      </div>
    {/if}

    <div class="grid">
      <label class="small field">{n.mode === "ap" ? "Hotspot name" : "Network name"}
        <input id="network-ssid" type="text" value={shown("ssid")} disabled={locked} autocomplete="off" spellcheck="false"
          aria-invalid={!!error("ssid")} oninput={(e) => typing("ssid", e.currentTarget.value, false)} onchange={(e) => typing("ssid", e.currentTarget.value, true)} />
        {#if error("ssid")}<span class="err">Not saved: {error("ssid")}.</span>{:else}<span class="muted">1 to {LIMITS.ssidMax} bytes, no quotes or backslashes.</span>{/if}
      </label>
      <div class="field small">
        <label for="network-psk">{n.mode === "ap" ? "Hotspot password" : "Network password"}</label>
        <div class="row nowrap">
          <input id="network-psk" type={showPsk ? "text" : "password"} value={shown("psk")} disabled={locked} autocomplete="off" spellcheck="false"
            aria-invalid={!!error("psk")} oninput={(e) => typing("psk", e.currentTarget.value, false)} onchange={(e) => typing("psk", e.currentTarget.value, true)} />
          <button type="button" class="ghost" onclick={() => (showPsk = !showPsk)} aria-pressed={showPsk}>{showPsk ? "Hide" : "Show"}</button>
        </div>
        {#if error("psk")}<span class="err">Not saved: {error("psk")}.</span>
        {:else}<span class="muted">{LIMITS.pskMin} to {LIMITS.pskMax} ASCII characters, no quotes or backslashes; empty: an open network.</span>{/if}
      </div>
      {#if n.mode === "ap"}
        <label class="small field">Channel
          <select id="network-channel" value={n.channel} disabled={locked} onchange={(e) => save("channel", Number(e.currentTarget.value))}>
            {#each channels as c (c)}<option value={c}>{c} (2.4 GHz)</option>{/each}
          </select>
        </label>
      {/if}
    </div>

    <p class="small muted">
      Start it from More → Network on the goggles (choose it again to stop), or let Screen Cast do it. These settings apply the next time the link comes up.
      {#if n.mode === "ap"}The goggles' address on their hotspot is <span class="mono">{AP_ADDRESS}</span>.{:else}The goggles' address is given by your network (your router lists it).{/if}
      Watch Screen Cast with <code>tg screencast --discover</code>.
    </p>
  {/if}
</section>

<style>
  .net { gap: 12px; min-width: 0; }
  .mode { max-width: 460px; }
  select { width: 100%; min-width: 0; }
  h4 { font-size: 15px; margin: 0; }
  .grid { display: grid; gap: 12px; grid-template-columns: repeat(auto-fit, minmax(min(220px, 100%), 1fr)); max-width: 720px; }
  .field { display: grid; gap: 5px; font-weight: 560; align-content: start; min-width: 0; }
  .field > span { font-weight: 400; }
  .nowrap { flex-wrap: nowrap; gap: 6px; min-width: 0; }
  .nowrap input { flex: 1; min-width: 0; }
  input[aria-invalid="true"] { border-color: var(--bad); }
  .err { color: var(--bad); }
</style>
