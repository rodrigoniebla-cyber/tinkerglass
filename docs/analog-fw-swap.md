# Design note: pigeon SDR firmware swap (analog FPV surface)

Experimental. No code yet. Captures the attack surface so a future `mods/analog/` mod
can load third-party radio firmware (e.g. Visor-style analog FPV demod) onto the
goggles' pigeon SDR chip. **This is a sketch, not a plan to implement now** —
see "Reality check" below.

Full technical findings live in the gitignored research notes at
[`dji-research/goggles3-analog/FINDINGS.md`](../dji-research/goggles3-analog/FINDINGS.md).

## Reality check (read first)

This writeup is useful only if three hypotheses all hold:

- H1 — the five second-stage sparrow2 images are encrypted-only, with no post-decryption
  signature or MAC check inside the pigeon chip.
- H2 — some way exists (held by Visor, open-source projects, or us eventually)
  to produce accepted ciphertext for those slots.
- H3 — swapping those five images while leaving `bootarea.img` stock is enough to
  run custom pigeon code with a working-enough RF front-end.

We have **not verified any of these on hardware**. Until we do (see "First
experiment"), do not treat this design as actionable. The right next step is a
one-shot feasibility test, not infrastructure buildout.

## What we might build eventually (the installer)

A mod that overlays `/vendor/modem_firmware/sparrow2/<variant>/<allow-listed-file>`
with user-supplied files from `/data/dji/mods/analog/firmware/<variant>/`, so that
`dji_sdrs_agent` loads custom pigeon firmware instead of stock. Per-file allow-list,
not whole-folder overlay, so a half-populated mod folder can't brick pairing.

## What we cannot build today (the payload)

The custom `.img` files themselves. Producing one requires either the pigeon chip's
hardware decrypt key or an equivalent ciphertext-production capability. Our mod
is the installer side only — useful once blobs exist.

## Layering

```
  /data/dji/mods/analog/firmware/<variant>/*.img   user-supplied, encrypted blobs
                       │
                       ▼ (overlay mechanism — see below)
  /vendor/modem_firmware/sparrow2/<variant>/*.img  stock files, read-only
                       │
                       ▼ loaded by
  dji_sdrs_agent → sa_copy_fw_to_pigeon_default → brload + fastboot → pigeon chip
```

`bootarea.img` is signed and MUST stay stock (chain-of-trust root). Only the five
second-stage images (`ap.img`, `cp.img`, `dsp.img`, `l1c.img`, `scp.img`) are
replacement targets. `rf_nvram.bin` + `cp_nvram.bin` should also stay stock to
preserve regulatory calibration.

## First experiment (before any mod code)

Direct-stock-loader validation on hardware:

1. Pick a non-critical slot — `scp.img` is the smallest. Back up the stock bytes.
2. Stage an obviously-broken replacement at a known path (not in `/vendor`).
3. Stop `dji_sdrs_agent`, reset pigeon via GPIO0, run `brload` + `fastboot` with
   explicit paths: stock `bootarea.img` + the broken `scp.img`.
4. Observe how pigeon rejects — error from `fastboot`, or silent accept + boot fail,
   or hang. The failure mode tells us whether the loader does post-decrypt validation,
   and it bounds whether an overlay mod would brick the device if someone supplies
   an unencrypted file.

This tests H1 without building any tgd plumbing. If pigeon silently accepts junk
ciphertext and only fails at runtime, bind-mount / LD_PRELOAD both become viable.
If `fastboot` refuses it, we need to understand its validation step first.

## Overlay mechanism — three options (only after first experiment passes)

### Option 1: per-file bind mount (preferred if it works)

An init.rc hook (tgd-managed) that runs before `dji_sdrs_agent` and, for each
allow-listed sub-image the user has supplied, executes:

```sh
mount --bind /data/dji/mods/analog/firmware/<variant>/<file> \
             /vendor/modem_firmware/sparrow2/<variant>/<file>
```

Per-file, not whole-folder: a half-populated mod folder must not take down pairing.
The allow-list rejects `bootarea.img` and `*_nvram.bin`.

Pros:
- Transparent to `dji_sdrs_agent`. No LD_PRELOAD, no process surgery.
- Easy to remove (umount reverts).
- Works per-variant, so user can override one drone's firmware without affecting others.

Cons:
- Needs SELinux policy allowing `mount` on `/vendor/modem_firmware/sparrow2/*` from
  the context tgd runs as. Probably blocked by stock policy and needs a tinkerglass
  policy addition.
- `/vendor` is `ro,seclabel,relatime` — bind over a subdirectory is fine (the mount
  table shows `/vendor` is a normal mount, not an overlay), but kernel config must
  include `CONFIG_BLK_DEV_INITRD` + bind support (standard on Android, should be OK).

### Option 2: LD_PRELOAD on `dji_sdrs_agent`

Add a tinkerglass preload target for system services (not just the UI session) and
hook `open`/`openat`. When path matches `/vendor/modem_firmware/sparrow2/<variant>/<f>`
and `/data/dji/mods/analog/firmware/<variant>/<f>` exists, redirect.

Pros:
- Works without touching mount policy.
- Can be enabled/disabled per-boot via `dji.sdrs_agent_service` prop.

Cons:
- Needs new tgd plumbing. Today's `spawn_ui` adds LD_PRELOAD only to the UI;
  system services are init-spawned, so we'd need either an init.rc override or a
  pre-exec wrapper inserted into the service start line.
- `dji_sdrs_agent` may pass firmware paths to `brload` / `fastboot` as argv, not
  reopen them itself. If so, the LD_PRELOAD has to live in `brload` and `fastboot`
  (children of dji_sdrs_agent) and those must inherit it — AGENTS.md trap: children
  of `dji_glasses` inherit LD_PRELOAD, but `dji_sdrs_agent` is separate and its
  children's inheritance is not guaranteed.

### Option 3: binary shim

Replace the path-handling wrapper in a new service that calls `brload` / `fastboot`
with rewritten paths. Means replicating the logic of `sa_copy_fw_to_pigeon_default`
in open source, which is big and brittle. Not recommended unless 1 and 2 both fail.

## Milestones

1. **One-shot bind-mount feasibility test** (needs goggles + a safe-to-restore
   firmware folder). Verify: can `mount --bind` succeed from tgd's domain? Does
   `dji_sdrs_agent` restart pick up the new path?
2. **tgd hook for pre-service overlay** — a new entry in the mod manifest that
   declares "overlay X over Y before service Z starts".
3. **mods/analog/ scaffold** — directories, `mod.json`, docs. No C code until a
   payload exists; this mod is pure config + an overlay slot.
4. **Documentation on how to produce an encrypted .img** — pointer to upstream
   work, if any ever appears.

## Safety

- `bootarea.img` MUST NOT be overridable. Mod config should allow-list only the
  five second-stage images.
- `cmpu_pro` fastboot slot MUST NOT be writable from this mod. Flashing it locks
  the device permanently. (The stock `pro_sparrow2_0.sh` is the one that does this,
  which is why AGENTS.md rule 2 says never run it.)
- Mod must cleanly disable itself (removing the overlay) if the mod user-folder
  is empty or missing a complete file set, so a half-populated folder doesn't
  brick pairing.

## References

- Attack-surface writeup: [dji-research/goggles3-analog/FINDINGS.md](../dji-research/goggles3-analog/FINDINGS.md)
- Similar prior art: the Visor plugin (closed-source commercial mod, unknown
  distribution mechanism).
- DJI's own production scripts (in dji-research/configs/): `get_upload_sparrow2_0.sh`,
  `pro_sparrow2_0.sh`, `test_sparrow2_link.sh`.
