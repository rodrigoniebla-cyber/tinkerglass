<script module lang="ts">
  /** The two settings this panel shows itself; the mod card's form leaves them out. */
  export const handles = ["font", "icons"];
</script>

<script lang="ts">
  // osd_fonts: pick the overlay's typeface and its symbols independently, and turn any font file into
  // a text layer here (the goggles cannot rasterise a TTF: the .dpf holds the finished cells).
  import { app } from "#web/app.svelte.ts";
  import type { Manifest } from "#core/manifest.ts";
  import { dataPath } from "#core/goggles.ts";
  import { drawRow, fontToTextLayer, loadFontFace, readSheets, type Sheet } from "./dpf.ts";

  let { manifest }: { manifest: Manifest } = $props();

  const FONT = "osd_fonts.dpf";
  const fonts = $derived(manifest.config?.font?.options ?? []);
  const icons = $derived(manifest.config?.icons?.options ?? []);
  let font = $state("auto");
  let icon = $state("auto");
  let working = $state(false);
  let note = $state("");
  let canvas: HTMLCanvasElement | undefined = $state();
  let previewError = $state("");

  // what the overlay will look like: the chosen text layer, read from the goggles and drawn with
  // the codes a Betaflight OSD sends (a text layer's cells are the ASCII slots only)
  const SAMPLE = "ALT 32M  LQ 99  0.0V 99%";
  const native = (name: string) => (name === "auto" ? "inav" : name);
  const layerPath = (name: string) =>
    name === "uploaded" ? dataPath("osd_fonts", FONT) : `/vendor/tinkerglass/current/mods/osd_fonts/assets/text-${name}.dpf`;

  $effect(() => {
    const g = app.g;
    const name = native(font);
    if (!g || !canvas) return;
    let live = true;
    previewError = "";
    (async () => {
      const bytes = await g.readFile(layerPath(name));
      if (!bytes?.length) throw new Error("no such layer on the goggles");
      const sheet = readSheets(bytes)[0];
      if (!live) return;
      drawRow(canvas!, sheet, [...SAMPLE].map((ch) => ch.charCodeAt(0)));
    })().catch((e) => { if (live) previewError = e instanceof Error ? e.message : String(e); });
    return () => { live = false; };
  });

  $effect(() => {
    const g = app.g;
    void app.configTick;
    if (!g) return;
    g.getConfig("osd_fonts").then((c) => {
      font = c.font ?? String(manifest.config?.font?.default ?? "auto");
      icon = c.icons ?? String(manifest.config?.icons?.default ?? "auto");
    }, () => {});
  });

  async function set(key: string, value: string) {
    if (!app.g) return;
    await app.setConfig("osd_fonts", { [key]: value });
    if (app.error) return;
    if (key === "font") font = value; else icon = value;
  }

  async function convert(file: File) {
    if (!app.g) return;
    working = true;
    note = "";
    try {
      const family = await loadFontFace(file);
      const layer = fontToTextLayer(family);
      await app.setData("osd_fonts", FONT, layer);
      if (app.error) return;
      await set("font", "uploaded");
      note = `${file.name}: ${(layer.length / 1024).toFixed(0)} KB written to the goggles.`;
    } catch (e) {
      app.error = e instanceof Error ? e.message : String(e);
    } finally {
      working = false;
    }
  }

  function picked(el: HTMLInputElement) {
    const f = el.files?.[0];
    el.value = "";
    if (f) void convert(f);
  }
</script>

<div class="stack fields">
  <div class="field">
    <span class="small">Preview</span>
    <canvas bind:this={canvas} class="preview" aria-label="Preview of the overlay typeface"></canvas>
    {#if previewError}<span class="small muted">no preview: {previewError}</span>{/if}
  </div>
  <div class="field">
    <label class="small">Typeface
      <select value={font} onchange={(e) => set("font", e.currentTarget.value)} disabled={!!app.busy}>
        {#each fonts as o (o)}<option value={o}>{o}</option>{/each}
      </select></label>
    <span class="small muted">{manifest.config?.font?.help}</span>
  </div>
  <div class="field">
    <label class="small">Symbols
      <select value={icon} onchange={(e) => set("icons", e.currentTarget.value)} disabled={!!app.busy}>
        {#each icons as o (o)}<option value={o}>{o}</option>{/each}
      </select></label>
    <span class="small muted">{manifest.config?.icons?.help}</span>
  </div>
  <div class="field">
    <label class="small">Your own typeface (.ttf, .otf)
      <input type="file" accept=".ttf,.otf,font/ttf,font/otf" onchange={(e) => picked(e.currentTarget)} disabled={working || !!app.busy} /></label>
    <span class="small muted">
      Converted here into the goggles' own atlas format and chosen as <code>uploaded</code>; the
      symbols keep coming from the setting above. A wide font is shrunk until the widest glyph fits
      its cell.
    </span>
    {#if working}<span class="small">Converting…</span>{/if}
    {#if note}<span class="small muted">{note}</span>{/if}
  </div>
</div>

<style>
  .preview { max-width: 100%; border-radius: var(--r-sm); border: 1px solid var(--line); }
  .fields { gap: 14px; }
  .field { display: grid; gap: 4px; max-width: 460px; }
  label.small { display: grid; gap: 5px; font-weight: 560; }
</style>
