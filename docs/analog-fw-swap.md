# Design note: pigeon SDR firmware swap (analog FPV surface)

Experimental. Captures the attack surface for one approach to analog FPV on
Goggles 3 — swapping third-party radio firmware onto the pigeon SDR chip.

> **Pivot #2 — 2026-12-05 PM.** Static RE of `dji_sdrs_agent` is complete.
> Full report in the gitignored `dji-research/goggles3-analog/raw-iq-tap-findings.md`.
> Short version: **the AP has no raw-IQ interface visible on stock firmware.**
> Pigeon talks to the AP only over USB bulk endpoints (vid 0x2CA3 pid 0x1020);
> iface 3 (ep 0x84) carries already-demodulated digital liveview video (not
> I/Q), and iface 6 (`sdr_dump`, ep 0x87) is a dormant dump channel shipped
> with `status: 0` that MIGHT emit something if flipped via a `DJI_JSON`
> env-override — but whether it carries raw I/Q is unknown without hardware
> probing. No AP-side tuning code exists at all; tuning is a DUML command
> forwarded to pigeon.
>
> **This means firmware swap (the rest of this doc) may still be the right
> path.** If tomorrow's hardware probes show iface 6 silent and iface 3
> demodulated-only, Visor must be doing a pigeon-side change after all, and
> the `mods/analog/` installer we built is the tool for it. H1 is back in the
> "maybe correct" bucket, not parked.
>
> Three concrete hardware probes queued for tomorrow are in the raw-iq-tap
> findings report §4. They distinguish "raw I/Q over sdr_dump" vs "iface 3
> demodulated only" vs "nothing stock exposes raw" in one session.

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

## The variant list is JSON

Variant names the service accepts come from `/system/etc/dji.json` at
`sdrs_agent_service.configuration.multi_type_compatibility.multi_type_list`,
which has `multi_type_default: "wa520"` and 9 `support_type` entries
(wa520, wa233, wa140, wm1695, wa521, za530_lite, za530_pro, wa020, wa530).
Each entry has `drone_type`, `sdr_id`, `drone_name`, `firmware_fold`, `nvram_fold`.

An unknown name in `pigeon_current_type` makes `dji_sdrs_agent` silently fall
back to `multi_type_default` and rewrite the pointer file back — self-healing,
good for safety, bad for custom-variant mods.

## Milestones

1. **Variant-switch service-restart test** (safe, no pigeon flash) — ✅ **DONE 2026-12-04.**
   Wrote `wa530` to `pigeon_current_type`, toggled `dji.sdrs_agent_service`, confirmed
   via inode comparison that the top-level `/vendor/modem_firmware/sparrow2/*.img`
   hardlinks now point at wa530's inodes. Restored to `wa520`, verified back. Goggles
   stayed healthy. Mechanism confirmed.
2. **Custom-variant service-restart test** — ✅ **DONE 2026-12-04.** Created
   `/vendor/modem_firmware/sparrow2/analog/` with hardlinks to wa520, wrote
   `analog` to `pigeon_current_type`, restarted service. Service rejected
   `analog` (not in dji.json), silently fell back to `wa520`, rewrote the pointer.
   Cleaned up (rm -rf analog/, remount ro), verified back to stock.
3. **Pick a custom-variant approach.** ✅ **DECIDED 2026-12-04:** approach B.
   Approach A was tried first (`bind-mount a modded dji.json over /system/etc/dji.json`)
   and **does not work on Goggles 3:** `/system` is a dm-verity-verified mount and
   the kernel returns `EINVAL` on any `MS_BIND` that targets it, even from a
   permissive context. An LD_PRELOAD variant was also rejected because `dji_sdrs_agent`
   is a system service, not a UI-session child — tgd's `spawn_ui` is the only path
   that installs our preload, and adding a system-service preload would need new
   runtime plumbing. Approach B (repurpose an existing slot) avoids `/system`
   entirely and lives in user space.
4. **mods/analog/ scaffold (approach B)** — ✅ **DONE 2026-12-04.** `mods/analog/`
   with `bridge/analog_overlay.c` (enable/disable/status) and three menu entries.
   Default repurpose slot is `wa530`. End-to-end hardware test: enable backs up
   wa530 to `/data/dji/mods/analog/backup/wa530/` (0 customs overwritten in test),
   writes `wa530` to `pigeon_current_type`, restarts `dji_sdrs_agent`; inode
   verification confirmed the top-level `/vendor/modem_firmware/sparrow2/*.img`
   hardlinks flipped to wa530 (205/206/208/210/213). Disable restores from backup,
   sets `wa520` back, restarts service; inodes back to wa520 (183/184/186/188/191),
   all 5 files `match=YES`. Goggles healthy throughout.
5. **Full-boot test with real blobs** — blocked on obtaining working encrypted
   `.img` files for the five second-stage slots. Needs a known recovery path
   if pigeon refuses to boot (does the service fall back to stock? Unknown.
   Approach B is already self-recoverable to stock via `disable`.)
6. **Documentation on how to produce an encrypted .img** — pointer to upstream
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
