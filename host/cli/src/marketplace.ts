// `./tg marketplace` — read-only catalog browser. Fetch a catalog.json and
// print it; one row per mod, newest version shown. Default URL in
// host/core/src/marketplace.ts; override with --repo=<url>.
import { readFileSync } from "node:fs";
import { DEFAULT_CATALOG_URL, loadCatalog, type Catalog } from "../../core/src/marketplace.ts";
import { register, type Args, type Out } from "./registry.ts";

const flagStr = (a: Args, k: string) =>
  typeof a.flags.get(k) === "string" ? String(a.flags.get(k)) : undefined;

async function nodeFetch(url: string): Promise<string> {
  // file:// is handy for tests and air-gapped use; everything else goes through node's fetch
  if (url.startsWith("file://")) return readFileSync(new URL(url), "utf8");
  if (url.startsWith("/")) return readFileSync(url, "utf8");
  const r = await fetch(url, { headers: { accept: "application/json" } });
  if (!r.ok) throw new Error(`fetch ${url}: HTTP ${r.status} ${r.statusText}`);
  return await r.text();
}

function sourceOf(a: Args): string {
  return flagStr(a, "repo") ?? DEFAULT_CATALOG_URL;
}

function printList(cat: Catalog, out: Out, source: string, json: boolean): void {
  if (json) {
    out("", {
      ok: true,
      source,
      catalog: cat.name,
      updated_at: cat.updated_at,
      mods: cat.mods.map((m) => ({
        id: m.id,
        name: m.name,
        author: m.author,
        category: m.category,
        latest: m.versions[0]?.version ?? null,
        versions: m.versions.length,
      })),
    });
    return;
  }
  out(`${cat.name} (${cat.mods.length} mods, updated ${cat.updated_at})`);
  out(`source: ${source}`);
  out("");
  const width = Math.max(4, ...cat.mods.map((m) => m.id.length));
  for (const m of cat.mods) {
    const latest = m.versions[0];
    const stamp = latest ? `${latest.version}` : "(no versions)";
    out(`  ${m.id.padEnd(width)}  ${stamp.padEnd(10)}  ${m.name} — ${m.description}`);
  }
}

register("marketplace", {
  summary:
    "read-only catalog browser (list, show); --repo=<url> overrides the default catalog, " +
    "which lives at raw.githubusercontent.com/tinkerglass-org/marketplace/main/catalog.json",
  usage: "tg marketplace <list|show> [mod] [--repo=<url>]",
  run: async (a, out) => {
    const sub = a.pos[0] ?? "list";
    const source = sourceOf(a);
    let cat: Catalog;
    try {
      cat = await loadCatalog(source, nodeFetch);
    } catch (e) {
      const msg = e instanceof Error ? e.message : String(e);
      out(`error: ${msg}`, { ok: false, error: msg });
      return 1;
    }
    if (sub === "list") {
      printList(cat, out, source, a.json);
      return 0;
    }
    if (sub === "show") {
      const id = a.pos[1];
      if (!id) {
        out("error: `tg marketplace show` needs a mod id", { ok: false, error: "missing mod id" });
        return 2;
      }
      const mod = cat.mods.find((m) => m.id === id);
      if (!mod) {
        out(`error: no mod "${id}" in ${source}`, { ok: false, error: `mod not found: ${id}` });
        return 1;
      }
      if (a.json) {
        out("", { ok: true, source, mod });
        return 0;
      }
      out(`${mod.name} (${mod.id}) — ${mod.category}`);
      out(`by ${mod.author}`);
      if (mod.homepage) out(mod.homepage);
      out("");
      out(mod.description);
      out("");
      out("versions:");
      for (const v of mod.versions) {
        const fw = v.min_fw || v.max_fw ? ` [fw ${v.min_fw ?? "*"}..${v.max_fw ?? "*"}]` : "";
        out(`  ${v.version}  ${v.published_at}${fw}`);
        if (v.changelog) out(`    ${v.changelog}`);
      }
      return 0;
    }
    out(`unknown subcommand: ${sub} (expected list or show)`, { ok: false, error: `unknown subcommand ${sub}` });
    return 2;
  },
});
