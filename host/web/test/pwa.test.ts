// Installable app: manifest, icons, colours (lib/pwa.ts), the PNG encoder they use.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { encodePng } from "../../core/src/png.ts";
import { COLORS, DARK, ICONS, iconPng, iconRgba, MARK, markScale, webManifest } from "../src/lib/pwa.ts";
import { checkManifest, pixel, readPng } from "./checks.ts";

const css = readFileSync(new URL("../src/app.css", import.meta.url), "utf8");
const token = (block: string, name: string) => block.match(new RegExp(`--${name}:\\s*(#[0-9a-f]{6})`))?.[1];

test("manifest and theme colours are app.css's tokens", () => {
  const light = css.slice(css.indexOf(":root {"), css.indexOf("@media (prefers-color-scheme: dark)"));
  const dark = css.slice(css.indexOf("@media (prefers-color-scheme: dark)"));
  assert.equal(COLORS.bg, token(light, "bg"));
  assert.equal(COLORS.accent, token(light, "accent"));
  assert.equal(COLORS.accentInk, token(light, "accent-ink"));
  assert.equal(COLORS.warn, token(light, "warn"));
  assert.equal(COLORS.warnSoft, token(light, "warn-soft"));
  assert.equal(DARK.bg, token(dark, "bg"));
  assert.equal(DARK.warnSoft, token(dark, "warn-soft"));
});

test("the manifest is installable and follows the base path", () => {
  for (const base of ["", "/tinkerglass", "/pr-42"]) {
    const url = `https://example.test${base}/manifest.webmanifest`;
    const { start, scope, icons } = checkManifest({ ...webManifest({ preview: false }) }, url);
    assert.equal(start.pathname, `${base}/app/`);
    assert.equal(scope.pathname, `${base}/`);
    for (const i of icons) assert.ok(i.url.pathname.startsWith(`${base}/icons/`), i.url.pathname);
  }
  assert.equal(webManifest({ preview: false }).name, "tinkerglass");
});

test("a preview's manifest can't be taken for the real app", () => {
  const p = webManifest({ preview: true, pr: "42" });
  checkManifest({ ...p }, "https://pr-42.example.test/manifest.webmanifest");
  assert.match(p.name, /preview #42/);
  assert.match(p.short_name, /#42/);
  assert.notEqual(p.theme_color, webManifest({ preview: false }).theme_color);
});

test("the development manifest is distinct from production and PR previews", () => {
  const dev = webManifest({ preview: true, dev: true });
  checkManifest({ ...dev }, "https://dev.example.test/manifest.webmanifest");
  assert.match(dev.name, /development/);
  assert.notEqual(dev.name, webManifest({ preview: false }).name);
  assert.notEqual(dev.name, webManifest({ preview: true, pr: "42" }).name);
  assert.equal(dev.theme_color, COLORS.warnSoft);
});

test("icons: valid PNGs of the listed sizes; the two-lens mark is white on the accent colour", () => {
  const hex = (c: string) => [1, 3, 5].map((i) => parseInt(c.slice(i, i + 2), 16));
  for (const icon of ICONS) {
    const png = readPng(iconPng(icon));
    assert.deepEqual([png.w, png.h], [icon.size, icon.size], icon.file);
    const s = icon.size, c = Math.floor(s / 2);
    const k = markScale(s, icon.purpose), front = c - Math.round(MARK.lens * k), back = c + Math.round(MARK.lens * k);
    assert.deepEqual(pixel(png, front, c), [255, 255, 255, 255], `${icon.file}: the dot`);
    assert.deepEqual(pixel(png, front - Math.round(61 * k), c), [...hex(COLORS.accent), 255], `${icon.file}: between dot and ring`);
    assert.deepEqual(pixel(png, front - Math.round(MARK.ring * k), c), [255, 255, 255, 255], `${icon.file}: the front ring`);
    const faded = hex(COLORS.accent).map((v) => Math.round(v + (255 - v) * MARK.back));
    assert.deepEqual(pixel(png, back + Math.round(MARK.ring * k), c), [...faded, 255], `${icon.file}: the back ring, faded`);
    assert.equal(pixel(png, 0, 0)[3], icon.purpose === "maskable" ? 255 : 0, `${icon.file}: corner`);
    if (icon.purpose === "maskable") {
      // Android may cut a maskable icon to a circle of 40 % of its size: the mark stays inside
      const fill = [...hex(COLORS.accent), 255].join();
      let outside = 0;
      for (let y = 0; y < s; y++) for (let x = 0; x < s; x++)
        if (Math.hypot(x + 0.5 - s / 2, y + 0.5 - s / 2) > 0.4 * s && pixel(png, x, y).join() !== fill) outside++;
      assert.equal(outside, 0, "pixels of the mark outside the safe zone");
    }
  }
  assert.deepEqual(pixel(readPng(encodePng(192, 192, iconRgba(192, "any", true))), 20, 96), [...hex(COLORS.warn), 255], "previews: warning colour");
});
