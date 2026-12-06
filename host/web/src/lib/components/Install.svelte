<script lang="ts">
  // Install (or change the mods): the mods to choose from, already ticked as recommended,
  // one primary action. "Try" (until the goggles restart) is the secondary one, except on
  // PR previews, where it comes first.
  import { app } from "#web/app.svelte.ts";
  import { isCore, type Manifest } from "#core/manifest.ts";
  import { IS_DEV } from "#web/site.ts";
  import Icon, { type IconName } from "./Icon.svelte";

  const mods = $derived(
    (app.bundle?.meta.mods ?? []).filter((m) => !isCore(m.manifest.id) && (app.devMode || !m.manifest.experimental)),
  );
  let chosen = $state<string[]>(app.selection());
  const reinstall = $derived(!!app.status?.installed);
  const blocked = $derived(!!app.busy);
  const icon = (m: Manifest): IconName => m.id === "pcdisplay" ? "monitor" : m.id === "background" ? "image" : m.id === "sounds" ? "bolt" : "puzzle";

  function toggle(id: string, on: boolean) {
    chosen = on ? [...new Set([...chosen, id])] : chosen.filter((x) => x !== id);
  }
  const go = (ram: boolean) => app.install(chosen, { ram });
</script>

<div class="stack">
  {#if app.legacy?.running}
    <div class="note warn">
      <Icon name="alert" />
      <strong>The older mod framework natartos is running.</strong>
      <span>Restart the goggles (it doesn't start by itself), then connect again.</span>
    </div>
  {:else if app.legacy?.present}
    <div class="note plain">
      <Icon name="info" />
      <strong>natartos{app.legacy.version ? ` ${app.legacy.version}` : ""} is on the goggles.</strong>
      <span>Installing tinkerglass replaces it. Trying first leaves it alone.</span>
    </div>
  {/if}

  {#if !reinstall}
    <div class="note warn" data-testid="experimental-warning">
      <Icon name="alert" />
      <strong>Experimental software.</strong>
      <span>
        tinkerglass is early and not made or supported by DJI. It has been tested with firmware 01.00.1600
        only. Installing it can have unexpected effects on your goggles, and you use it at your own risk. Any failure
        falls back to the stock menu, and stock system files are never changed.
      </span>
    </div>
  {/if}

  <div class="card main">
    <div class="row between head">
      <div class="stack tight">
        <span class="eyebrow">{reinstall ? "Your mods" : "Ready to install"}</span>
        <h2>{reinstall ? "Choose your mods" : "Install tinkerglass"} <span class="ver">{app.bundle?.meta.version ?? ""}</span></h2>
      </div>
      {#if reinstall}<button class="ghost" onclick={() => (app.screen = "overview")} disabled={!!app.busy}>Cancel</button>{/if}
    </div>
    <p class="muted">
      {#if app.tryDefault}
        {IS_DEV ? "This development build may be unstable." : "This is a preview of unreviewed code."} "Try" runs it until the goggles restart; nothing stays on them.
      {:else if reinstall}
        The goggles' menu restarts once with the new choice. Your settings stay.
      {:else}
        The mods start right away and appear in the goggles' menu. They run until you switch the goggles off; you can
        make them start by themselves afterwards.
      {/if}
    </p>

    <ul class="mods" aria-label="Mods">
      {#each mods as m (m.manifest.id)}
        {@const x = m.manifest}
        {@const on = chosen.includes(x.id)}
        <li>
          <label class="mod" class:on>
            <input type="checkbox" checked={on} onchange={(e) => toggle(x.id, e.currentTarget.checked)} />
            <span class="mico"><Icon name={icon(x)} size={22} /></span>
            <span class="body">
              <span class="name"><strong>{x.name}</strong>
                {#if x.default}<span class="pill accent">Recommended</span>{/if}
                {#if x.experimental}<span class="pill warn">Experimental</span>{/if}</span>
              <span class="muted small">{x.summary}</span>
              {#if x.firmware && app.fw?.status === "supported" && app.fw.version && !x.firmware.includes(app.fw.version)}
                <span class="small warn">Tested on firmware {x.firmware.join(", ")} only.</span>
              {/if}
            </span>
            <span class="tick" aria-hidden="true"><Icon name="check" size={16} /></span>
          </label>
        </li>
      {/each}
    </ul>

    <!-- natartos running: nothing can be installed until the goggles restart (see the note above) -->
    {#if !app.legacy?.running}
    <div class="row actions">
      {#if app.tryDefault}
        <button class="primary big" onclick={() => go(true)} disabled={blocked}><Icon name="play" /> Try until restart</button>
        <button class="big" onclick={() => go(false)} disabled={blocked}>Install</button>
      {:else}
        <button class="primary big" onclick={() => go(false)} disabled={blocked}>
          <Icon name="download" /> {reinstall ? `Install ${chosen.length} mod${chosen.length === 1 ? "" : "s"}` : "Install"}
        </button>
        <!-- not when installed: a try would hide the installed mods until the next restart -->
        {#if !reinstall}<button class="big ghost" onclick={() => go(true)} disabled={blocked}>Just try it (until restart)</button>{/if}
      {/if}
    </div>
    {/if}
    <p class="small muted">{chosen.length} of {mods.length} selected. The display and menu services come with every install.</p>
  </div>

  {#if app.lines.length}
    <details class="small"><summary>Connection details</summary><pre class="log">{app.lines.join("\n")}</pre></details>
  {/if}
</div>

<style>
  .main { padding: 26px; gap: 18px; }
  .tight { gap: 4px; }
  .head { align-items: flex-start; }
  .ver { color: var(--muted); font-weight: 500; font-size: 0.7em; }
  .mods { list-style: none; margin: 0; padding: 0; display: grid; gap: 10px; grid-template-columns: repeat(auto-fit, minmax(min(320px, 100%), 1fr)); }
  .mod { display: flex; gap: 14px; align-items: flex-start; padding: 14px 16px; border: 1.5px solid var(--line); border-radius: 12px; cursor: pointer;
    transition: border-color 0.15s, background-color 0.15s; height: 100%; min-height: 44px; }
  .mod:hover { border-color: var(--line-strong); }
  .mod.on { border-color: var(--accent); background: color-mix(in srgb, var(--accent-soft) 45%, var(--surface)); }
  .mod input { position: absolute; opacity: 0; width: 1px; height: 1px; }
  .mod:has(input:focus-visible) { outline: 2px solid var(--accent); outline-offset: 2px; }
  .mico { display: inline-grid; place-items: center; width: 40px; height: 40px; border-radius: 11px; background: var(--surface-2); color: var(--muted); flex: none; }
  .on .mico { background: var(--accent-soft); color: var(--accent); }
  .body { display: grid; gap: 3px; flex: 1; min-width: 0; }
  .name { display: flex; gap: 8px; align-items: center; flex-wrap: wrap; }
  .tick { width: 24px; height: 24px; border-radius: 50%; border: 1.5px solid var(--line-strong); display: inline-grid; place-items: center; flex: none; color: transparent; }
  .on .tick { background: var(--accent); border-color: var(--accent); color: var(--accent-ink); }
  .warn { color: var(--warn); }
  .actions { gap: 12px; }
  @media (max-width: 600px) {
    .main { padding: 18px; }
    .mod { padding: 12px; gap: 12px; }
    .mico { width: 34px; height: 34px; }
    /* the primary action stays in reach while the list scrolls */
    .actions { position: sticky; bottom: 0; z-index: 2; margin-inline: -18px; padding: 12px 18px max(12px, env(safe-area-inset-bottom, 0px));
      background: color-mix(in srgb, var(--surface) 92%, transparent); backdrop-filter: blur(6px); border-top: 1px solid var(--line); gap: 8px; }
    .actions .big { width: 100%; min-height: 48px; padding-block: 12px; }
  }
</style>
