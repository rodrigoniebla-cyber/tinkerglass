// Marketplace catalog client. Reads a `catalog.json` from a GitHub-hosted URL
// (or an override), validates the shape and exposes a typed view. Keep this
// module pure: no filesystem, no network client state, no node:fs — the CLI
// and the host app wire their own fetch and storage in.

export const DEFAULT_CATALOG_URL =
  "https://raw.githubusercontent.com/tinkerglass-org/marketplace/main/catalog.json";

export const CATALOG_VERSION = 1;

/** One release of a mod. */
export interface CatalogVersion {
  version: string;
  bundle_url: string;
  bundle_size: number;
  sha256: string;
  signature: string;
  min_fw: string | null;
  max_fw: string | null;
  min_app: string;
  published_at: string;
  changelog: string;
}

/** One mod entry in the catalog. */
export interface CatalogMod {
  id: string;
  name: string;
  author: string;
  category: "video" | "flight" | "utility" | "system";
  description: string;
  tags: string[];
  icon?: string;
  screenshots?: string[];
  homepage?: string;
  versions: CatalogVersion[];
}

/** Root `catalog.json`. */
export interface Catalog {
  catalog_version: number;
  name: string;
  updated_at: string;
  signing_key_fingerprint?: string;
  mods: CatalogMod[];
}

/** Shape check — throws with a message naming the field at fault. */
export function validateCatalog(x: unknown): Catalog {
  const c = x as Catalog | null;
  if (!c || typeof c !== "object") throw new Error("catalog must be a JSON object");
  if (c.catalog_version !== CATALOG_VERSION) {
    throw new Error(`catalog_version ${c.catalog_version} unsupported (want ${CATALOG_VERSION})`);
  }
  if (typeof c.name !== "string") throw new Error("catalog.name must be a string");
  if (typeof c.updated_at !== "string") throw new Error("catalog.updated_at must be a string");
  if (!Array.isArray(c.mods)) throw new Error("catalog.mods must be an array");
  const ids = new Set<string>();
  for (const m of c.mods) validateMod(m, ids);
  return c;
}

function validateMod(m: CatalogMod, ids: Set<string>): void {
  if (!m || typeof m !== "object") throw new Error("mod must be an object");
  if (typeof m.id !== "string" || !/^[a-z][a-z0-9-]*$/.test(m.id)) {
    throw new Error(`mod.id "${m.id}" must be lowercase kebab-case`);
  }
  if (ids.has(m.id)) throw new Error(`duplicate mod.id "${m.id}"`);
  ids.add(m.id);
  if (typeof m.name !== "string") throw new Error(`mod ${m.id}: name must be a string`);
  if (!["video", "flight", "utility", "system"].includes(m.category)) {
    throw new Error(`mod ${m.id}: category "${m.category}" not recognized`);
  }
  if (!Array.isArray(m.versions) || m.versions.length === 0) {
    throw new Error(`mod ${m.id}: versions must be a non-empty array`);
  }
  for (const v of m.versions) validateVersion(m.id, v);
}

function validateVersion(modId: string, v: CatalogVersion): void {
  if (typeof v.version !== "string") throw new Error(`mod ${modId}: version string missing`);
  if (!/^https:\/\/github\.com\//.test(v.bundle_url)) {
    throw new Error(`mod ${modId} @ ${v.version}: bundle_url must be a github.com URL`);
  }
  if (typeof v.sha256 !== "string" || !/^[0-9a-f]{64}$/.test(v.sha256)) {
    throw new Error(`mod ${modId} @ ${v.version}: sha256 must be 64 hex chars`);
  }
  if (typeof v.bundle_size !== "number" || v.bundle_size <= 0) {
    throw new Error(`mod ${modId} @ ${v.version}: bundle_size must be a positive number`);
  }
  if (typeof v.signature !== "string" || v.signature.length === 0) {
    throw new Error(`mod ${modId} @ ${v.version}: signature required (base64 ed25519)`);
  }
}

/** Compare semver-ish versions (`a` vs `b`). Returns -1/0/1. Non-numeric tails compare lexicographically. */
export function cmpVersion(a: string, b: string): number {
  const pa = a.split(".");
  const pb = b.split(".");
  for (let i = 0; i < Math.max(pa.length, pb.length); i++) {
    const na = Number(pa[i] ?? "0");
    const nb = Number(pb[i] ?? "0");
    if (!isNaN(na) && !isNaN(nb)) {
      if (na !== nb) return na < nb ? -1 : 1;
      continue;
    }
    const sa = pa[i] ?? "";
    const sb = pb[i] ?? "";
    if (sa !== sb) return sa < sb ? -1 : 1;
  }
  return 0;
}

/** Pick the newest version compatible with the host app and (optionally) the firmware build. */
export function pickVersion(
  mod: CatalogMod,
  opts: { appVersion: string; fwVersion?: string },
): CatalogVersion | null {
  for (const v of mod.versions) {
    if (cmpVersion(opts.appVersion, v.min_app) < 0) continue;
    if (opts.fwVersion && v.min_fw && cmpVersion(opts.fwVersion, v.min_fw) < 0) continue;
    if (opts.fwVersion && v.max_fw && cmpVersion(opts.fwVersion, v.max_fw) > 0) continue;
    return v;
  }
  return null;
}

/** Fetch + validate. `fetcher` returns the raw JSON text. */
export async function loadCatalog(
  url: string,
  fetcher: (u: string) => Promise<string>,
): Promise<Catalog> {
  const text = await fetcher(url);
  let parsed: unknown;
  try {
    parsed = JSON.parse(text);
  } catch (e) {
    const msg = e instanceof Error ? e.message : String(e);
    throw new Error(`catalog at ${url} is not valid JSON: ${msg}`);
  }
  return validateCatalog(parsed);
}
