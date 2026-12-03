<script lang="ts">
  import {
    DEFAULT_CATALOG_URL,
    loadCatalog,
    type Catalog,
    type CatalogMod,
  } from "$lib/marketplace";

  let catalog: Catalog | null = $state(null);
  let error: string | null = $state(null);
  let loading = $state(true);
  let query = $state("");

  async function textFetch(u: string): Promise<string> {
    const res = await fetch(u);
    if (!res.ok) throw new Error(`fetch failed: HTTP ${res.status}`);
    return await res.text();
  }

  async function reload() {
    loading = true;
    error = null;
    try {
      catalog = await loadCatalog(DEFAULT_CATALOG_URL, textFetch);
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
      catalog = null;
    } finally {
      loading = false;
    }
  }

  $effect(() => {
    reload();
  });

  const filtered = $derived.by<CatalogMod[]>(() => {
    if (!catalog) return [];
    const q = query.toLowerCase().trim();
    if (!q) return catalog.mods;
    return catalog.mods.filter(
      (m) =>
        m.id.toLowerCase().includes(q) ||
        m.name.toLowerCase().includes(q) ||
        m.tags.some((t) => t.toLowerCase().includes(q)),
    );
  });

  function latest(mod: CatalogMod): string {
    return mod.versions[0]?.version ?? "—";
  }
</script>

<div class="page">
  <header class="toolbar">
    <h1>Marketplace</h1>
    <input
      type="search"
      placeholder="Search by id, name, or tag"
      bind:value={query}
      aria-label="Search mods"
    />
  </header>

  {#if loading}
    <p class="status">Loading catalog…</p>
  {:else if error}
    <div class="error" role="alert">
      <p>Failed to load the catalog: {error}</p>
      <button type="button" onclick={reload}>Retry</button>
    </div>
  {:else if filtered.length === 0}
    <p class="status">
      {catalog && catalog.mods.length > 0 ? "No mods match your search." : "This catalog has no mods yet."}
    </p>
  {:else}
    <ul class="grid">
      {#each filtered as mod (mod.id)}
        <li class="card">
          <a href={`/marketplace/${mod.id}`}>
            <div class="row">
              <h2>{mod.name}</h2>
              <span class="badge">{mod.category}</span>
            </div>
            <p class="id">{mod.id}</p>
            <p class="desc">{mod.description}</p>
            <p class="meta">Version {latest(mod)} · by {mod.author}</p>
          </a>
        </li>
      {/each}
    </ul>
  {/if}
</div>

<style>
  .page {
    max-width: 1000px;
    margin: 0 auto;
    padding: 24px;
    font-family: system-ui, sans-serif;
    color: #111;
  }
  .toolbar {
    display: flex;
    align-items: center;
    gap: 12px;
    margin-bottom: 24px;
    flex-wrap: wrap;
  }
  h1 {
    font-size: 1.5rem;
    margin: 0;
  }
  input[type="search"] {
    padding: 6px 10px;
    font-size: 1rem;
    border: 1px solid #ccc;
    border-radius: 6px;
    flex: 1;
    min-width: 200px;
  }
  .status {
    color: #666;
  }
  .grid {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(260px, 1fr));
    gap: 16px;
    list-style: none;
    padding: 0;
    margin: 0;
  }
  .card {
    border: 1px solid #ddd;
    border-radius: 8px;
    padding: 16px;
    background: #fff;
    transition: box-shadow 0.15s ease;
  }
  .card:hover {
    box-shadow: 0 1px 3px rgba(0, 0, 0, 0.1);
  }
  .card a {
    text-decoration: none;
    color: inherit;
    display: block;
  }
  .row {
    display: flex;
    justify-content: space-between;
    align-items: baseline;
    gap: 8px;
  }
  .card h2 {
    font-size: 1.05rem;
    margin: 0 0 4px 0;
  }
  .badge {
    font-size: 0.7rem;
    padding: 2px 8px;
    border: 1px solid #999;
    border-radius: 4px;
    text-transform: uppercase;
    letter-spacing: 0.05em;
    color: #555;
  }
  .id {
    font-size: 0.8rem;
    color: #666;
    margin: 0 0 8px 0;
    font-family: ui-monospace, monospace;
  }
  .desc {
    font-size: 0.9rem;
    color: #333;
    margin: 0 0 10px 0;
    line-height: 1.4;
  }
  .meta {
    font-size: 0.8rem;
    color: #888;
    margin: 0;
  }
  .error {
    padding: 16px;
    border: 1px solid #c33;
    background: #fdecec;
    color: #700;
    border-radius: 6px;
  }
  .error button {
    margin-top: 8px;
    padding: 6px 12px;
    cursor: pointer;
  }
</style>
