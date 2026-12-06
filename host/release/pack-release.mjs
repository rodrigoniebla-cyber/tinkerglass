// Release zip = the device bundle + the built site (host/web/build) + serve.mjs + README.txt and the
// licence and notice files, so one download runs the app locally. The site embeds the plain device
// bundle; this zip is a superset of it (readBundle ignores entries outside files/). Usage: node host/release/pack-release.mjs <bundle.zip>
import { readdirSync, readFileSync, statSync, writeFileSync } from "node:fs";
import { join, relative, sep } from "node:path";
import { unzipSync, zipSync } from "fflate";

const zipPath = process.argv[2];
if (!zipPath) { console.error("usage: pack-release.mjs <bundle.zip>"); process.exit(2); }
const entries = unzipSync(readFileSync(zipPath));
const walk = (d) => readdirSync(d).flatMap((n) => (statSync(join(d, n)).isDirectory() ? walk(join(d, n)) : [join(d, n)]));
const site = "host/web/build";
for (const f of walk(site)) entries[`site/${relative(site, f).split(sep).join("/")}`] = readFileSync(f);
for (const f of ["LICENSE", "NOTICE", "THIRD-PARTY-NOTICES"]) entries[f] = readFileSync(f);
entries["serve.mjs"] = readFileSync("host/release/serve.mjs");
entries["README.txt"] = readFileSync("host/release/README.txt");
writeFileSync(zipPath, zipSync(entries, { level: 6, mtime: new Date("2026-01-01T00:00:00Z") }));
console.log(`${zipPath}: ${Object.keys(entries).length} entries`);
