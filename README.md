# tinkerglass

**Browser-managed mod platform for the DJI Goggles 3** — install, configure, and run mods over USB without modifying stock system partitions.

<h2 align="center"><a href="https://tinkerglass.org/app/">Launch the Web App</a></h2>

<p align="center">
  <code>tinkerglass.org/app</code>
  <br>
  <sub>Chrome or Edge over USB (desktop or Android) · nothing to download</sub>
</p>

> [!WARNING]
> **Experimental software.** tinkerglass is in early development and is not affiliated with, authorized, or endorsed by DJI. Validated on firmware `01.00.1600`; use at your own risk. See [docs/safety.md](docs/safety.md) for hardware validation status.

![The tinkerglass settings on the goggles, over the stock home screen with the Aurora background](docs/images/settings-on-goggles.png)

*More → tinkerglass settings on the goggles: mod settings rendered over the stock menu (captured with `./tg dev snap`).*

## Highlights

- **Non-destructive on-device runtime:** A 50 KB launcher/supervisor (`tgd`), preload loader, and isolated mod directories. `/system` is never written and stock files remain untouched. On any startup or health-check failure, tinkerglass rolls back to the previous version or falls back cleanly to the stock menu.
- **Zero-install web app:** Connect via WebUSB, install in one click, and manage mods from an overview. Advanced tools (terminal, remote screen, raw status) live behind Developer mode. Works offline as an installable PWA.
- **Scriptable CLI (`./tg`):** Build, push RAM-only tries, stream unified logs, inspect status, and test pull requests from the terminal. Every command supports `--json`.

## Included Mods

| Mod | Description |
|---|---|
| [PC Display](mods/pcdisplay) | Stream a PC monitor to the goggles over USB with hardware decoding and head tracking (pairs with [eyepiece-pc](https://github.com/tinkerglass-org/eyepiece-pc)). |
| [Background](mods/background) | Replace the home screen background with bundled presets (`tinkerglass`, `Aurora`, `Stars`, `Contours`) or a custom image. |
| [OSD fonts](mods/osd_fonts) | Choose the typeface and the symbols of a Betaflight or INAV OSD overlay, and the typeface of the goggles' own readouts (voltage, battery, timer, bitrate; spacing and icons stay DJI's): INAV's and Betaflight's own sets, Atkinson Hyperlegible, or your own font converted in the app. |
| [Button sounds](mods/sounds) | Customize navigation buzzer sounds (soft clicks, chimes, bubbles, wood, tick, or off) and volume while keeping stock warnings intact *(experimental)*. |
| [template](mods/template) | Minimal starter template for authoring new mods. |
| Core ([display](device/core/display), [menu](device/core/menu)) | Always installed: *More* menu integration, UI-hide lease, and health monitoring. |

## Recon tools (experimental mods)

Three read-only probe binaries ship with the experimental mods. They
help identify what the stock DJI firmware is doing so v0.2 of each mod
can target the right subsystem. All are safe under SELinux enforcing
(read-only ioctls or `/proc` metadata only). Run them with
`--help` for details.

| Probe | What it finds |
|---|---|
| `mods/camera_pip/bin/camera_probe` | Which `/dev/v4l-subdev*` carries the Real View camera's live format |
| `mods/font_engine/bin/font_probe` | The biggest read-only mmap regions in `dji_glasses` — candidate baked-in glyph atlases |
| `mods/mobile_bitrate/bin/duml_probe` | DUML character-device endpoints and the daemon holding each one open |

See [docs/next-session.md](docs/next-session.md) for the step-by-step
hardware runbook.

## Quick Start

1. Power on the goggles (firmware `01.00.1600`) and connect them over USB.
2. Open the [web app](https://tinkerglass.org/app/) (or run `./tg web` locally).
3. Click **Connect**, then **Install** (or **Try** for a RAM-only session that resets on reboot).

## Development

```sh
pnpm install          # Requires Node.js >= 24
./tg doctor           # Check local tools (adb, Android NDK, gh); Windows: .\tg or pnpm tg
./tg web              # Build mods and start the dev app at http://localhost:5173/app/
./tg dev push         # Build and push the working tree to RAM on the goggles
./tg logs -f          # Follow unified device, bridge, and kernel logs
./tg dev test         # Run host test suite (tgd safety, install flow, planner, DUML)
```

Documentation: [Development & releases](docs/dev.md) · [Writing a mod](docs/mods.md) · [Architecture](docs/architecture.md) · [Safety & hardware status](docs/safety.md) · [Agent instructions](AGENTS.md)

## Repository Layout

```text
contract/        Single source of truth for device paths, labels, limits, and firmware matrix
device/sdk/      Mod SDK (tg.h) and shared hardware hub interface (tg_hub.h)
device/runtime/  tgd (launcher, supervisor, installer), preload loader, init .rc
device/core/     core.display, core.menu, core.settings, core.hub
mods/<id>/       Mod manifest (mod.json), C sources, assets, and optional web/Panel.svelte
host/core/       Shared TypeScript core used by both the web app and CLI
host/cli/        ./tg CLI
host/web/        SvelteKit static web app
```

## License

AGPL-3.0-or-later. Based on [toolya](https://toolya.dev) and [natartos](https://github.com/grom-labs/natartos) by grom-labs; see [NOTICE](NOTICE). Not affiliated with, authorized, or endorsed by DJI.
