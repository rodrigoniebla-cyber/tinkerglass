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

## What the service already gives us (passive observation 2026-12-04)

Restarting `dji_sdrs_agent` via its own sanctioned prop toggle
(`setprop dji.sdrs_agent_service 0` then `1`) runs the whole file-linking phase
without flashing pigeon. The linking step is DJI's own code:

```
mount -o remount,rw /vendor
Link: /vendor/modem_firmware/sparrow2/<variant>/<file>.img -> /vendor/modem_firmware/sparrow2/<file>.img
...
mount -o remount,ro /vendor
```

So the mod doesn't need to add bind-mount or LD_PRELOAD plumbing to redirect paths —
the service already consumes a variant selector (`/cali/sdr/nvram/pigeon_current_type`,
5 bytes, writable) and does the linking itself. Pigeon is only re-flashed at full
OS boot, so a variant swap persists only after reboot.

## First experiment (safe, service-restart only — no boot, no pigeon flash)

1. Back up `/cali/sdr/nvram/pigeon_current_type` (5 bytes, usually `wa520`).
2. Write a different-but-existing variant name (e.g. `wa530`) into it.
3. Restart `dji_sdrs_agent` via the service prop.
4. Read logcat for the service's re-link output — confirms the service accepts
   the new name and re-links from `/vendor/modem_firmware/sparrow2/wa530/`.
5. Restore the backup and restart the service again.

This proves the variant-switch mechanism without any `/vendor` modification and
without any pigeon flash. Fully reversible with one `cp` and one prop toggle.

If step 4 works, the follow-up is: create `/vendor/modem_firmware/sparrow2/analog/`
(requires a `mount -o remount,rw /vendor` transaction, same one the service uses)
with hard links to `wa520`'s files, set `pigeon_current_type` to `analog`, restart,
and verify the service accepts a mod-defined variant name. That's the actual
installer-mechanism test. Still no pigeon re-flash.

The old brload/fastboot direct-call plan is retired — pigeon re-flash requires
a full OS boot, and we haven't needed that path.

## Overlay mechanism — now simplified

The service already handles it. Our mod just needs to:

1. On install: `mount -o remount,rw /vendor`, create `/vendor/modem_firmware/sparrow2/analog/`
   with the user's `.img` files for the five second-stage slots and hard links
   back to `wa520` for the `*_nvram.bin` and `*.bin` entries we do NOT want to
   override (chain-of-trust + regulatory calibration).
2. On activate: write `analog` to `/cali/sdr/nvram/pigeon_current_type` and restart
   `dji_sdrs_agent` for the re-link, then `reboot` for pigeon to actually run the
   new firmware. (Service-restart alone exercises the linking; only a full boot
   reflashes pigeon.)
3. On deactivate: write `wa520` back (or whatever the backup records) and restart.
4. On uninstall: deactivate, then `rm -rf /vendor/modem_firmware/sparrow2/analog`
   (rw transaction again), then `mount -o remount,ro /vendor`.

The allow-list — `bootarea.img`, `rf_nvram.bin`, `cp_nvram.bin`, `share_info.bin` —
must be hard-linked from `wa520`, never overridden by user files. These are the
chain-of-trust / regulatory / shared-descriptor pieces that must stay stock.

## Milestones

1. **Variant-switch service-restart test** (safe, no pigeon flash) — ✅ **DONE 2026-12-04.**
   Wrote `wa530` to `pigeon_current_type`, toggled `dji.sdrs_agent_service`, confirmed
   via inode comparison that the top-level `/vendor/modem_firmware/sparrow2/*.img`
   hardlinks now point at wa530's inodes. Restored to `wa520`, verified back. Goggles
   stayed healthy. Mechanism confirmed.
2. **Custom-variant service-restart test** — create `/vendor/modem_firmware/sparrow2/analog/`
   with hardlinks to `wa520`, write `analog` to `pigeon_current_type`, restart,
   observe. Restore.
3. **mods/analog/ scaffold** — `mod.json`, docs. The install/uninstall logic
   is a small shell script or C bridge calling `mount` + `ln` + property writes.
   No C hooks, no tgd plumbing needed.
4. **Full-boot test with placeholder blobs** — populate `analog/` with recognizable
   non-stock files, reboot goggles, see where pigeon's boot fails. Confirms what
   validation `brload` + pigeon ROM does on the second-stage images. Needs a known
   recovery path if pigeon refuses to boot (service falls back to stock? Needs test).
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
