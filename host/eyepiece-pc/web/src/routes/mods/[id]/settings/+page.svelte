<script lang="ts">
  import { page } from "$app/state";
  import type { Manifest } from "$lib/mod-config";
  import ModConfigForm from "$lib/components/ModConfigForm.svelte";

  type Value = boolean | string | number;

  const id = $derived(page.params.id);

  let manifest: Manifest | null = $state(null);
  let values: Record<string, Value> = $state({});
  let loading = $state(true);
  let error: string | null = $state(null);

  async function reload(): Promise<void> {
    loading = true;
    error = null;
    try {
      const res = await fetch(`/api/mods/${id}`);
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const data = (await res.json()) as { manifest: Manifest; values?: Record<string, Value> };
      manifest = data.manifest;
      values = data.values ?? {};
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
      manifest = null;
    } finally {
      loading = false;
    }
  }

  $effect(() => {
    void id;
    void reload();
  });

  async function onSave(next: Record<string, Value>): Promise<void> {
    const res = await fetch(`/api/mods/${id}/config`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(next),
    });
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    values = { ...values, ...next };
  }
</script>

<div class="page">
  <header class="toolbar">
    <a class="back" href="/">← Back</a>
    <h1>{manifest?.name ?? "Mod settings"}</h1>
    {#if manifest}<span class="id">{manifest.id}</span>{/if}
  </header>

  {#if loading}
    <p class="status">Loading mod settings…</p>
  {:else if error}
    <div class="err" role="alert">
      <p>Failed to load settings: {error}</p>
      <button type="button" onclick={reload}>Retry</button>
    </div>
  {:else if !manifest || !manifest.config || Object.keys(manifest.config).length === 0}
    <p class="status">This mod has no configurable settings.</p>
  {:else}
    <ModConfigForm fields={manifest.config} values={values} onSave={onSave} />
  {/if}
</div>

<style>
  .page {
    max-width: 700px;
    margin: 0 auto;
    padding: 24px;
    font-family: system-ui, sans-serif;
    color: #111;
  }
  .toolbar {
    display: flex;
    align-items: baseline;
    gap: 12px;
    margin-bottom: 24px;
    flex-wrap: wrap;
  }
  .back {
    color: #1a73e8;
    text-decoration: none;
    font-size: 0.9rem;
  }
  .back:hover {
    text-decoration: underline;
  }
  h1 {
    font-size: 1.5rem;
    margin: 0;
  }
  .id {
    color: #666;
    font-family: ui-monospace, monospace;
    font-size: 0.85rem;
  }
  .status {
    color: #666;
  }
  .err {
    padding: 16px;
    border: 1px solid #c33;
    background: #fdecec;
    color: #700;
    border-radius: 6px;
  }
  .err button {
    margin-top: 8px;
    padding: 6px 12px;
    cursor: pointer;
    border: 1px solid #ddd;
    border-radius: 6px;
    background: #fff;
    color: #111;
  }
</style>
