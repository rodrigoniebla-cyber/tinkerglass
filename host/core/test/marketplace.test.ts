import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { resolve, dirname } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { cmpVersion, loadCatalog, pickVersion, validateCatalog } from "../src/marketplace.ts";

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");

const sampleSha = "a".repeat(64);
const sampleSig = "A".repeat(88);

const base = (over: Record<string, unknown> = {}) => ({
  version: "1.0.0",
  bundle_url: "https://github.com/o/r/releases/download/x/x.zip",
  bundle_size: 1,
  sha256: sampleSha,
  signature: sampleSig,
  min_fw: null,
  max_fw: null,
  min_app: "0.1.0",
  published_at: "2026-01-01T00:00:00Z",
  changelog: "",
  ...over,
});

const mod = (over: Record<string, unknown> = {}) => ({
  id: "foo",
  name: "Foo",
  author: "me",
  category: "utility",
  description: "",
  tags: [],
  versions: [base()],
  ...over,
});

const catalog = (over: Record<string, unknown> = {}) => ({
  catalog_version: 1,
  name: "T",
  updated_at: "2026-01-01T00:00:00Z",
  mods: [mod()],
  ...over,
});

test("validateCatalog accepts a minimal catalog", () => {
  assert.doesNotThrow(() => validateCatalog(catalog()));
});

test("validateCatalog rejects wrong catalog_version", () => {
  assert.throws(() => validateCatalog(catalog({ catalog_version: 0 })), /catalog_version 0/);
});

test("validateCatalog rejects a non-github bundle_url", () => {
  const c = catalog({ mods: [mod({ versions: [base({ bundle_url: "https://evil.example.com/x.zip" })] })] });
  assert.throws(() => validateCatalog(c), /bundle_url must be a github\.com URL/);
});

test("validateCatalog rejects short sha256", () => {
  const c = catalog({ mods: [mod({ versions: [base({ sha256: "deadbeef" })] })] });
  assert.throws(() => validateCatalog(c), /sha256 must be 64 hex/);
});

test("validateCatalog rejects duplicate mod ids", () => {
  const c = catalog({ mods: [mod(), mod()] });
  assert.throws(() => validateCatalog(c), /duplicate mod\.id/);
});

test("validateCatalog rejects bad mod id casing", () => {
  const c = catalog({ mods: [mod({ id: "Foo_Bar" })] });
  assert.throws(() => validateCatalog(c), /kebab-case/);
});

test("validateCatalog rejects unknown category", () => {
  const c = catalog({ mods: [mod({ category: "nonsense" })] });
  assert.throws(() => validateCatalog(c), /category "nonsense"/);
});

test("cmpVersion orders numerically", () => {
  assert.equal(cmpVersion("1.0.0", "1.0.0"), 0);
  assert.equal(cmpVersion("1.0.0", "1.0.1"), -1);
  assert.equal(cmpVersion("1.10.0", "1.2.0"), 1);
  assert.equal(cmpVersion("0.5", "0.5.0"), 0);
});

test("pickVersion skips versions needing a newer app", () => {
  const m = mod({
    versions: [
      base({ version: "2.0.0", min_app: "9.9.9" }),
      base({ version: "1.0.0", min_app: "0.1.0" }),
    ],
  });
  const got = pickVersion(m as never, { appVersion: "1.0.0" });
  assert.equal(got?.version, "1.0.0");
});

test("pickVersion filters by firmware range", () => {
  const m = mod({
    versions: [base({ min_fw: "02.00.0000" }), base({ version: "0.9.0", min_fw: null })],
  });
  const got = pickVersion(m as never, { appVersion: "1.0.0", fwVersion: "01.00.0000" });
  assert.equal(got?.version, "0.9.0");
});

test("loadCatalog surfaces JSON errors with the URL", async () => {
  await assert.rejects(
    () => loadCatalog("https://u.example.com/c.json", async () => "not json"),
    /c\.json is not valid JSON/,
  );
});

test("the committed example catalog parses", () => {
  const text = readFileSync(resolve(REPO, "docs/examples/catalog.json"), "utf8");
  assert.doesNotThrow(() => validateCatalog(JSON.parse(text)));
});
