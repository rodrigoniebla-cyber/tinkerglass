<script lang="ts">
  // Shared shell for every route: top nav, USB connection pill, global
  // toast stack. The Workspace (/) and its tabs still live inside +page.svelte;
  // this layout only decorates every route with the shared chrome.
  import { onMount, type Snippet } from "svelte";
  import { page } from "$app/stores";
  import { gogglesState, connectGoggles, probeGoggles } from "$lib/stores/goggles.svelte";
  import { toasts, pushToast } from "$lib/stores/toasts.svelte";

  let { children }: { children: Snippet } = $props();

  let popoverOpen = $state(false);

  onMount(() => {
    void probeGoggles();
  });

  async function handleConnect() {
    popoverOpen = false;
    try {
      await connectGoggles();
      pushToast(`Goggles connected: ${gogglesState.label ?? ""}`, "ok");
    } catch (err) {
      pushToast(`Connect failed: ${(err as Error)?.message ?? String(err)}`, "error");
    }
  }

  const path = $derived($page.url.pathname);
  const isHome = $derived(path === "/");
</script>

<nav class="topbar" aria-label="Primary">
  <a class="brand" href="/" aria-label="eyepiece home">
    <span class="mark">E</span>
    <span class="brand-text">
      <span class="name">eyepiece</span>
      <span class="sub">PC CONTROL</span>
    </span>
  </a>

  <ul class="tabs">
    <li><a href="/" class:active={isHome}>Home</a></li>
    <li><a href="/install" class:active={path.startsWith("/install")}>Install</a></li>
    <li><a href="/marketplace" class:active={path.startsWith("/marketplace")}>Marketplace</a></li>
    <li><a href="/send" class:active={path.startsWith("/send")}>Send</a></li>
    <li><a href="/mods" class:active={path.startsWith("/mods")}>Mods</a></li>
    <li><a href="/settings" class:active={path.startsWith("/settings")}>Settings</a></li>
    {#if !isHome}
      <li><a href="/" class="workspace-link">Workspace →</a></li>
    {/if}
  </ul>

  <div class="right">
    <button
      type="button"
      class="pill"
      class:connected={gogglesState.state === "connected"}
      onclick={() => (popoverOpen = !popoverOpen)}
      aria-expanded={popoverOpen}
      aria-haspopup="menu"
    >
      <span class="dot" class:connected={gogglesState.state === "connected"} aria-hidden="true"></span>
      {gogglesState.state === "connected" ? `Goggles: ${gogglesState.label ?? "connected"}` : "Goggles: disconnected"}
    </button>

    {#if popoverOpen}
      <div class="popover" role="menu" aria-label="Goggles USB">
        <div class="popover-ids">VID 11427 / PID 32</div>
        <button type="button" class="connect-btn" onclick={handleConnect}>
          {gogglesState.state === "connected" ? "Re-pair…" : "Connect…"}
        </button>
      </div>
    {/if}
  </div>
</nav>

<main>
  {@render children()}
</main>

<div class="toast-container" aria-live="polite">
  {#each toasts() as toast (toast.id)}
    <div
      class="toast"
      class:kind-ok={toast.kind === "ok"}
      class:kind-error={toast.kind === "error"}
      class:kind-info={toast.kind === "info"}
      role="status"
    >
      {toast.message}
    </div>
  {/each}
</div>

<style>
  .topbar {
    position: fixed;
    top: 0;
    left: 0;
    right: 0;
    height: 54px;
    background: #10211c;
    color: #d8f3e7;
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 24px;
    padding: 0 20px;
    z-index: 50;
    border-bottom: 1px solid #1e3b32;
  }
  .brand {
    display: flex;
    align-items: center;
    gap: 10px;
    text-decoration: none;
    color: inherit;
  }
  .mark {
    width: 24px;
    height: 24px;
    background: #9cddc9;
    color: #10211c;
    border-radius: 6px;
    display: grid;
    place-items: center;
    font-weight: 900;
    font-size: 14px;
    line-height: 1;
  }
  .brand-text { display: flex; flex-direction: column; line-height: 1; }
  .name { font-weight: 720; font-size: 15px; letter-spacing: -0.02em; }
  .sub { font-size: 10px; color: #71807a; font-weight: 650; letter-spacing: 0.12em; }

  .tabs {
    display: flex;
    gap: 2px;
    align-items: center;
    list-style: none;
    margin: 0;
    padding: 0;
    flex: 1;
    justify-content: center;
  }
  .tabs a {
    color: #95a59c;
    text-decoration: none;
    font-size: 13px;
    font-weight: 600;
    padding: 8px 14px;
    border-radius: 6px;
    border-bottom: 2px solid transparent;
  }
  .tabs a:hover { color: #d8f3e7; }
  .tabs a.active { color: #d8f3e7; border-bottom-color: #9cddc9; }
  .tabs .workspace-link {
    color: #9cddc9;
    margin-left: 12px;
  }

  .right { display: flex; align-items: center; gap: 12px; position: relative; }

  .pill {
    display: flex;
    align-items: center;
    gap: 8px;
    background: #1a352d;
    border: 1px solid #33413c;
    color: #95a59c;
    padding: 5px 12px;
    border-radius: 999px;
    font-size: 12px;
    font-weight: 600;
    cursor: pointer;
    font-family: inherit;
  }
  .pill.connected { color: #9cddc9; border-color: #2d5a49; background: #15332a; }
  .pill:focus-visible { outline: 2px solid #9cddc9; outline-offset: 2px; }
  .dot { width: 8px; height: 8px; border-radius: 50%; background: #5f6b66; }
  .dot.connected { background: #9cddc9; box-shadow: 0 0 6px #9cddc988; }

  .popover {
    position: absolute;
    top: calc(100% + 8px);
    right: 0;
    background: #10211c;
    border: 1px solid #2d5a49;
    color: #d8f3e7;
    padding: 12px;
    border-radius: 10px;
    font-size: 12px;
    min-width: 220px;
    z-index: 55;
    display: flex;
    flex-direction: column;
    gap: 10px;
    box-shadow: 0 10px 30px rgba(0,0,0,0.45);
  }
  .popover-ids { color: #71807a; letter-spacing: 0.04em; font-family: ui-monospace, monospace; }
  .connect-btn {
    width: 100%;
    background: #9cddc9;
    color: #10211c;
    border: 0;
    padding: 7px 10px;
    border-radius: 7px;
    font-weight: 700;
    font-size: 12px;
    cursor: pointer;
    font-family: inherit;
  }
  .connect-btn:hover { background: #b7e8d8; }

  main {
    padding-top: 54px;
    min-height: 100vh;
  }

  .toast-container {
    position: fixed;
    top: 66px;
    right: 16px;
    display: flex;
    flex-direction: column;
    gap: 8px;
    z-index: 100;
    pointer-events: none;
  }
  .toast {
    background: #1a352d;
    border: 1px solid #2d5a49;
    border-left: 4px solid #5aa9e6;
    color: #d8f3e7;
    padding: 10px 14px;
    border-radius: 8px;
    font-size: 13px;
    pointer-events: auto;
    min-width: 240px;
    max-width: 360px;
    box-shadow: 0 6px 18px rgba(0,0,0,0.5);
    animation: slideIn 180ms ease-out;
  }
  .toast.kind-ok { border-left-color: #9cddc9; }
  .toast.kind-error { border-left-color: #ef5a5a; }
  .toast.kind-info { border-left-color: #5aa9e6; }
  @keyframes slideIn {
    from { opacity: 0; transform: translateX(16px); }
    to   { opacity: 1; transform: translateX(0); }
  }

  @media (max-width: 720px) {
    .tabs { gap: 0; overflow-x: auto; justify-content: flex-start; }
    .tabs a { padding: 8px 8px; font-size: 12px; }
    .brand-text .sub { display: none; }
  }
</style>
