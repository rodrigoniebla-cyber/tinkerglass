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

  // Per-mod install status: "idle" | "downloading" | "ready" | "error:<msg>".
  // The browser's job (option 2 of the H plan) is to pick the verified bundle
  // up from the server's staging dir and hand it to the on-device installer.
  // The staged-fetch step is live here; the LinkGoggles-backed install() call
  // is the follow-up (see docs/resume-plan.md §H: needs a LinkGoggles→Device
  // adapter in host/core before install.ts can run over the link).
  let installStatus: Record<string, string> = $state({});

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

  async function install(mod: CatalogMod, event: MouseEvent) {
    event.preventDefault();
    event.stopPropagation();
    const v = mod.versions[0];
    if (!v) return;
    installStatus[mod.id] = "downloading";
    try {
      // 1. Server downloads + verifies sha256 + ed25519; stages to disk.
      const res = await fetch("/api/marketplace/install", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          url: v.bundle_url,
          sha256: v.sha256,
          expected_size: v.bundle_size,
          tag: `${mod.id}-${v.version}`,
        }),
      });
      const j = (await res.json()) as { ok: boolean; sha256?: string; bytes?: number; error?: string };
      if (!j.ok || !j.sha256) throw new Error(j.error ?? `HTTP ${res.status}`);
      // 2. Fetch the verified bundle out of staging (one-shot; server deletes
      //    after). The ArrayBuffer here is what readBundle() in host/core
      //    expects as its first arg once the LinkGoggles→Device adapter lands.
      const blobRes = await fetch(`/api/marketplace/staged/${encodeURIComponent(j.sha256)}`);
      if (!blobRes.ok) throw new Error(`staged fetch failed: HTTP ${blobRes.status}`);
      const buf = new Uint8Array(await blobRes.arrayBuffer());
      if (buf.length !== j.bytes) throw new Error(`bundle size mismatch: got ${buf.length}, expected ${j.bytes}`);
      // 3. TODO (follow-up): parse with readBundle() and run install() over LinkGoggles.
      //    Blocked on LinkGoggles→Device adapter; see docs/resume-plan.md §H.
      installStatus[mod.id] = `ready: ${buf.length} bytes verified (install-on-device: pending LinkGoggles adapter)`;
    } catch (e) {
      installStatus[mod.id] = `error: ${e instanceof Error ? e.message : String(e)}`;
    }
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
          <div class="install-row">
            <button
              type="button"
              class="install"
              disabled={installStatus[mod.id] === "downloading" || !mod.versions[0]}
              onclick={(e) => install(mod, e)}
            >{installStatus[mod.id] === "downloading" ? "Downloading…" : "Install"}</button>
            {#if installStatus[mod.id] && installStatus[mod.id] !== "downloading"}
              <span class="install-status" class:err={installStatus[mod.id].startsWith("error:")}>
                {installStatus[mod.id]}
              </span>
            {/if}
          </div>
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
  .install-row {
    display: flex;
    align-items: center;
    gap: 8px;
    margin-top: 10px;
    flex-wrap: wrap;
  }
  .install {
    padding: 4px 12px;
    font-size: 0.85rem;
    border: 1px solid #0a66c2;
    background: #0a66c2;
    color: #fff;
    border-radius: 4px;
    cursor: pointer;
  }
  .install:disabled {
    background: #888;
    border-color: #888;
    cursor: not-allowed;
  }
  .install-status {
    font-size: 0.75rem;
    color: #555;
    word-break: break-word;
  }
  .install-status.err {
    color: #a00;
  }
</style>
