<script lang="ts">
  type UpdateStatus = "idle" | "checking" | "up-to-date" | "update-available" | "fetch-error";
  type DownloadStatus = "idle" | "inflight" | "success" | "error";

  interface Latest {
    version: string;
    notes: string;
    published_at: string;
    sha256: string;
    url: string;
    size: number;
  }

  interface UpdateInfo {
    current: string;
    latest?: Latest | null;
  }

  let status: UpdateStatus = $state("idle");
  let currentVersion: string | null = $state(null);
  let latest: Latest | null = $state(null);
  let error: string | null = $state(null);
  let downloadStatus: DownloadStatus = $state("idle");
  let downloadError: string | null = $state(null);

  function formatSize(bytes: number): string {
    if (bytes < 1024) return `${bytes} B`;
    const kb = bytes / 1024;
    if (kb < 1024) return `${kb.toFixed(1)} KB`;
    const mb = kb / 1024;
    if (mb < 1024) return `${mb.toFixed(1)} MB`;
    return `${(mb / 1024).toFixed(1)} GB`;
  }

  async function check(): Promise<void> {
    status = "checking";
    error = null;
    latest = null;
    downloadStatus = "idle";
    downloadError = null;
    try {
      const res = await fetch("/api/updater/check");
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const data = (await res.json()) as UpdateInfo;
      currentVersion = data.current ?? null;
      if (data.latest) {
        latest = data.latest;
        status = "update-available";
      } else {
        status = "up-to-date";
      }
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
      status = "fetch-error";
    }
  }

  async function download(): Promise<void> {
    if (!latest) return;
    downloadStatus = "inflight";
    downloadError = null;
    try {
      const res = await fetch("/api/updater/download", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ url: latest.url, sha256: latest.sha256 }),
      });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      downloadStatus = "success";
    } catch (e) {
      downloadError = e instanceof Error ? e.message : String(e);
      downloadStatus = "error";
    }
  }
</script>

<div class="panel">
  <h1>Software updates</h1>
  <p class="muted">Manually check for a new version of the host app.</p>

  {#if status === "idle"}
    <p class="current">Current version: {currentVersion ?? "—"}</p>
    <button type="button" onclick={check}>Check for updates</button>
  {:else if status === "checking"}
    <p class="current">Current version: {currentVersion ?? "—"}</p>
    <button type="button" disabled>Checking…</button>
  {:else if status === "up-to-date"}
    <p class="current">Current version: {currentVersion ?? "—"}</p>
    <p class="ok">You're on the latest version ({currentVersion ?? "—"})</p>
    <button type="button" onclick={check}>Check for updates</button>
  {:else if status === "update-available" && latest}
    <p class="current">Current version: {currentVersion ?? "—"}</p>
    <p class="latest">Latest version: {latest.version}</p>
    <p class="notes">{latest.notes}</p>
    <p class="meta">Published {latest.published_at} · {formatSize(latest.size)}</p>
    <p class="sha"><code>{latest.sha256}</code></p>
    {#if downloadStatus === "idle"}
      <button type="button" onclick={download}>Download</button>
    {:else if downloadStatus === "inflight"}
      <button type="button" disabled>Downloading…</button>
    {:else if downloadStatus === "success"}
      <p class="ok">Download complete.</p>
      <button type="button" onclick={check}>Check for updates</button>
    {:else if downloadStatus === "error"}
      <p class="err">Download failed: {downloadError}</p>
      <button type="button" onclick={download}>Retry</button>
    {/if}
  {:else if status === "fetch-error"}
    <p class="err">Failed to check for updates: {error}</p>
    <button type="button" onclick={check}>Retry</button>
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
  .current { color: #666; font-size: 0.9rem; margin-bottom: 16px; }
  .ok { color: #0a7a2b; }
  .err { color: #900; }
  .latest { font-size: 1.1rem; font-weight: 600; margin: 0 0 8px 0; }
  .notes { color: #333; font-size: 0.9rem; margin: 0 0 8px 0; white-space: pre-wrap; }
  .meta { color: #666; font-size: 0.85rem; margin: 0 0 12px 0; }
  .sha { margin: 0 0 16px 0; }
  .sha code {
    font-family: ui-monospace, monospace;
    font-size: 0.8rem;
    color: #333;
    background: #f5f5f5;
    padding: 2px 6px;
    border-radius: 4px;
    word-break: break-all;
    overflow-wrap: break-word;
    display: inline-block;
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
  button:hover:not(:disabled) { background: #f5f5f5; }
  button:disabled { cursor: not-allowed; opacity: 0.6; }
</style>
