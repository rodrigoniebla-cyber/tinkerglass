<script lang="ts">
  // Settings landing: links to every settings sub-route. redesign.md §4 (updater)
  // and §7 (WiFi) are wired; the rest are placeholders until their endpoints land.
  interface Entry {
    href: string;
    title: string;
    desc: string;
    disabled?: boolean;
  }

  const entries: Entry[] = [
    { href: "/settings/update", title: "App updates", desc: "Check GitHub Releases and install eyepiece-pc updates." },
    { href: "/settings/wifi", title: "WiFi on goggles", desc: "Configure wireless networking on the goggles (SSID / PSK)." },
    { href: "#", title: "Permissive SELinux", desc: "Keep SELinux permissive while debugging mods. Not yet wired.", disabled: true },
    { href: "#", title: "Log level", desc: "Verbosity of the host app's log. Not yet wired.", disabled: true },
    { href: "#", title: "Marketplace repository URL", desc: "Switch to a fork of the catalog repo. Not yet wired.", disabled: true },
  ];
</script>

<div class="page">
  <div class="panel">
    <h1>Settings</h1>
    <div class="cards">
      {#each entries as e (e.title)}
        {#if e.disabled}
          <div class="card disabled" aria-disabled="true">
            <h2>{e.title} <span class="todo">soon</span></h2>
            <p>{e.desc}</p>
          </div>
        {:else}
          <a class="card" href={e.href}>
            <h2>{e.title}</h2>
            <p>{e.desc}</p>
          </a>
        {/if}
      {/each}
    </div>
  </div>
</div>

<style>
  .page { font-family: system-ui, sans-serif; padding: 24px; color: #111; }
  .panel {
    background: #fff;
    padding: 24px;
    border-radius: 10px;
    border: 1px solid #e3e6e8;
    max-width: 720px;
    margin: 0 auto;
  }
  h1 { margin: 0 0 16px; font-size: 1.4rem; }
  .cards { display: grid; gap: 12px; }
  .card {
    display: block;
    background: #fafafa;
    border: 1px solid #ddd;
    padding: 14px 16px;
    border-radius: 8px;
    text-decoration: none;
    color: inherit;
  }
  a.card:hover { background: #f0f3f6; border-color: #cfd6dc; }
  .card.disabled { opacity: 0.6; }
  .card h2 { margin: 0 0 6px; font-size: 1rem; display: flex; align-items: center; gap: 8px; }
  .card p { margin: 0; font-size: 0.85rem; color: #555; }
  .todo {
    font-size: 0.65rem;
    background: #eee;
    color: #555;
    padding: 1px 6px;
    border-radius: 999px;
    text-transform: uppercase;
    letter-spacing: 0.05em;
  }
</style>
