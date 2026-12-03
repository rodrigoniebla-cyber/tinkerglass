# Marketplace — catalog schema and repository layout

Status: schema stable; host client and `./tg marketplace list` landed. Goggle-side
client and `tgd` install path are specced in [redesign.md](redesign.md) §5–§6 and
not yet built.

The marketplace is a GitHub repository that serves a `catalog.json` at its root
plus mod bundles attached to GitHub Releases. This split keeps git history small
and lets the repo maintainer sign bundles with a workflow that never touches the
default branch.

## Repository layout

```
<catalog-repo>/
  catalog.json               # root manifest, served from refs/heads/main
  mods/<mod-id>/README.md    # optional long-form description
  mods/<mod-id>/screenshots/ # optional preview assets
```

Each `catalog.json` version points at a GitHub Release whose attached asset is
the bundle produced by `./tg dev build --only=<mod-id>`. The release tag is
`<mod-id>-<version>` (e.g. `screencast-1.3.0`), the asset name is the bundle
filename, and `signature` is a detached `ed25519` signature over the bundle
bytes. The maintainer's public key is baked into the host app at build time
and shipped alongside each goggle-side mod that fetches the catalog.

## Catalog schema

```jsonc
{
  "catalog_version": 1,
  "name": "Tinkerglass Official",
  "updated_at": "2026-12-02T00:00:00Z",
  "signing_key_fingerprint": "sha256:…",  // optional, advisory
  "mods": [
    {
      "id": "pcdisplay",
      "name": "PC Display",
      "author": "tinkerglass",
      "category": "video",            // one of: video, flight, utility, system
      "description": "Mirror your Mac/Windows screen on the goggles over USB.",
      "tags": ["screen", "usb", "display"],
      "icon": "mods/pcdisplay/icon.png",       // repo-relative
      "screenshots": [
        "mods/pcdisplay/screenshots/1.png"
      ],
      "homepage": "https://github.com/tinkerglass-org/tinkerglass",
      "versions": [
        {
          "version": "1.3.0",
          "bundle_url": "https://github.com/tinkerglass-org/tinkerglass/releases/download/pcdisplay-1.3.0/pcdisplay-1.3.0.zip",
          "bundle_size": 2874931,
          "sha256": "…64 hex chars…",
          "signature": "base64-ed25519-sig",
          "min_fw": "01.00.0100",       // matches ro.dji.build.version, nullable
          "max_fw": null,
          "min_app": "0.5.0",           // host app compatibility
          "published_at": "2026-12-02T00:00:00Z",
          "changelog": "Receive 30fps stable at 1080p; USB mode detection."
        }
      ]
    }
  ]
}
```

Rules:

- `id` matches the mod's directory under [mods/](../mods) and must be
  lowercase, kebab-case.
- `versions[0]` is the newest; the host picks the first entry whose `min_fw`
  / `max_fw` matches the current goggle and whose `min_app` matches the host.
- `bundle_url` must resolve to a GitHub Release asset so firmware behind
  strict proxies can fetch it; arbitrary CDNs aren't supported in v1.
- `sha256` is checked by the host before anything is handed to `tgd`.
- `signature` is `ed25519(sha256(bundle_bytes))` in base64; mismatches fail
  the install before anything is staged.

## Default repository and overrides

Default: `https://raw.githubusercontent.com/tinkerglass-org/marketplace/main/catalog.json`.
This is a placeholder — point at the real repo when it exists.

Users override via `--repo=<url>` on the CLI or by editing
`~/Library/Application Support/eyepiece/marketplace.json`:

```jsonc
{
  "repo_url": "https://raw.githubusercontent.com/myorg/catalog/main/catalog.json",
  "signing_key": "base64-public-key"   // optional; replaces the baked-in key
}
```

A custom signing key means you're trusting that maintainer; the host warns
loudly before the first install from an override repo.

## AGENTS.md mapping

- Rule 1 (no `/system` writes) — bundles install into `/data` (via RAM push)
  or go through `tgd` commit/finalize to `/vendor`. The marketplace client
  never writes `/vendor` directly.
- Rule 2 (only `tgd` writes `/vendor`) — the staging directory
  `/data/vendor/tinkerglass/stage/` ([contract/device.json](../contract/device.json):20)
  is where downloaded bundles land. Install is handed to `tgd`.
- Rule 4 (no DJI data in the repo) — `catalog.json`, bundles, and
  screenshots must not include DJI serials, firmware hashes, or decompiled
  code.

## Example

A minimal, working `catalog.json` lives at
[docs/examples/catalog.json](examples/catalog.json). It lists one mod with
one version and real SHA-256 placeholders you'd replace with the output of
`shasum -a 256 out/tinkerglass-<version>.zip`.
