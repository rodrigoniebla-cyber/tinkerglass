<script lang="ts">
  // /aio — all-in-one Mac/PC window for the goggles.
  //
  // One screen, one job: show (or send) the goggles' screen over USB. No
  // installer, no mod list — just Connect, then the combined Screen Cast panel
  // whose own tabs switch between "Goggles → this PC" and "This PC → goggles".
  //
  // `tg aio` launches this in Chrome's --app window so it reads as a native app,
  // but the route is also fine in a normal browser tab.
  import { app } from "#web/app.svelte.ts";
  import Connect from "#web/components/Connect.svelte";
  import Icon from "#web/components/Icon.svelte";
  import Message from "#web/components/Message.svelte";
  import Working from "#web/components/Working.svelte";
  import type { Manifest } from "#core/manifest.ts";
  import type { Component } from "svelte";

  // WebUSB preconditions (same gate the /app page uses).
  const ua = typeof navigator !== "undefined" ? navigator.userAgent : "";
  const webusb = typeof navigator !== "undefined" && "usb" in navigator && window.isSecureContext;
  const ios = /iPhone|iPad|iPod/.test(ua) || (/Macintosh/.test(ua) && navigator.maxTouchPoints > 1);

  // Load the Screen Cast panel directly: it already contains both directions.
  type PanelModule = { default: Component<{ manifest: Manifest }> };
  let Panel = $state<Component<{ manifest: Manifest }> | null>(null);
  let manifest = $state<Manifest | null>(null);
  let loadError = $state<string>("");

  $effect(() => {
    void (async () => {
      try {
        const p = (await import("#mods/screencast/web/Panel.svelte")) as unknown as PanelModule;
        Panel = p.default;
        // The manifest we ship — same shape ModCard would pass through.
        const m = (await import("#mods/screencast/mod.json")) as { default: Manifest };
        manifest = m.default;
      } catch (e) {
        loadError = e instanceof Error ? e.message : String(e);
      }
    })();
  });

  const connected = $derived(app.screen !== "start" && app.screen !== "connecting" && !!app.dev);
</script>

<svelte:head><title>tinkerglass — screen</title></svelte:head>

<section class="aio">
  <header class="bar">
    <span class="brand"><Icon name="goggles" size={20} /> <strong>tinkerglass</strong> · screen</span>
    <a class="chip link" href="http://localhost:4174/" target="_blank" rel="noopener noreferrer" title="PC Display sender (started by tg aio)">PC Display (sender)</a>
    {#if connected}
      <span class="chip ok" title="connected"><Icon name="check" size={14} /> connected</span>
      <button class="link" onclick={() => app.disconnect()}>Disconnect</button>
    {/if}
  </header>
  <p class="small muted">This window is the <strong>receive</strong> side (goggles → Mac). The <strong>send</strong> side (Mac → goggles) is eyepiece-pc, running in its own window at <a href="http://localhost:4174/" target="_blank" rel="noopener noreferrer">localhost:4174</a> — both are started together by <code>tg aio</code>.</p>

  {#if app.error && app.screen !== "working"}
    <div class="note bad" role="alert">
      <Icon name="alert" />
      <strong>Something went wrong</strong>
      <Message text={app.error} />
      <div><button class="link" onclick={() => (app.error = null)}>Dismiss</button></div>
    </div>
  {/if}

  {#if !webusb && !app.dev}
    <div class="stack unsupported">
      <span class="ico bad"><Icon name="unlink" size={24} /></span>
      {#if ios}
        <h2>iPhone and iPad can't do this</h2>
        <p>USB isn't allowed from any browser on iOS/iPadOS. Open this on a Mac or PC.</p>
      {:else if typeof window !== "undefined" && !window.isSecureContext}
        <h2>Open this page over https (or localhost)</h2>
        <p>Browsers only allow USB access on secure pages.</p>
      {:else}
        <h2>This browser can't talk to USB devices</h2>
        <p>Use Chrome, Edge, Brave or Arc. Running from <code>tg aio</code> uses the right one automatically.</p>
      {/if}
    </div>
  {:else if app.screen === "start" || app.screen === "connecting"}
    <Connect />
  {:else if app.screen === "working"}
    <Working />
  {:else}
    {#if loadError}
      <div class="note bad"><strong>Couldn't load the panel.</strong> <Message text={loadError} /></div>
    {:else if Panel && manifest}
      {@const P = Panel}
      <P {manifest} />
    {:else}
      <p class="small muted">Loading…</p>
    {/if}
  {/if}
</section>

<style>
  .aio { max-width: 980px; margin: 0 auto; padding: 16px 20px 32px; display: flex; flex-direction: column; gap: 12px; }
  .bar { display: flex; align-items: center; gap: 10px; padding-bottom: 8px; border-bottom: 1px solid var(--line, #333); }
  .brand { display: inline-flex; align-items: center; gap: 6px; }
  .bar .link { margin-left: auto; }
  .chip.ok { display: inline-flex; align-items: center; gap: 4px; padding: 2px 8px; border-radius: 10px; background: var(--ok-bg, rgba(0,180,80,0.12)); color: var(--ok-fg, #3cb371); font-size: 0.8rem; }
  .unsupported { text-align: center; padding: 40px 20px; gap: 8px; }
</style>
