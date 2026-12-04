# analog — pigeon SDR firmware-swap loader (experimental)

Installer side only. This mod lets third-party SDR firmware run on the
Goggles 3 pigeon chip by adding a new variant slot the goggles' own
`dji_sdrs_agent` will accept.

**This mod ships no payload.** You supply the encrypted `.img` files that
pigeon's hardware decrypt engine accepts. Without working blobs this mod
does nothing visible.

See [`docs/analog-fw-swap.md`](../../docs/analog-fw-swap.md) for the design
note and the attack-surface writeup. See
`dji-research/goggles3-analog/FINDINGS.md` (gitignored) for the full
hardware-level analysis.

## How it works

Three steps on enable (all reversible on disable):

1. Reads `/system/etc/dji.json`, injects a new `multi_type_list.support_type`
   entry named `analog`, writes the result to `/data/dji/mods/analog/dji.json.mod`,
   and **bind-mounts** it over `/system/etc/dji.json`. Kernel-side overlay only —
   no write to the `/system` block device, AGENTS.md rule 1 compliant.
2. Creates `/vendor/modem_firmware/sparrow2/analog/` and populates it with
   hard links to the stock `wa520` files. Replace these with your own
   encrypted blobs before rebooting (the links share inodes with `wa520`
   until you overwrite them).
3. Writes `analog` to `/cali/sdr/nvram/pigeon_current_type` and restarts
   `dji_sdrs_agent` via its service property so it re-reads the (now
   modified) variant list and re-links the top-level sparrow2 files from
   our `analog/` folder.

**Pigeon is only re-flashed on full OS boot.** The mod's service-restart
step is a dry run — it exercises the linking path but doesn't touch the
chip. Reboot the goggles to see pigeon actually load the new firmware.

## Menu

- **Analog FPV: enable** — perform the three steps above
- **Analog FPV: disable** — revert all three cleanly (umount, restore
  variant pointer, remove the analog/ dir, service restart)
- **Analog FPV: status** — print whether the overlay is active, which
  variant is selected, and whether the dji.json overlay is in place

## Supplying your own firmware

After `enable`, drop your custom files at:

```
/vendor/modem_firmware/sparrow2/analog/ap.img      # second-stage: your code
/vendor/modem_firmware/sparrow2/analog/cp.img
/vendor/modem_firmware/sparrow2/analog/dsp.img
/vendor/modem_firmware/sparrow2/analog/l1c.img
/vendor/modem_firmware/sparrow2/analog/scp.img
# Leave these linked from wa520 (stock chain-of-trust + regulatory):
#   cp_nvram.bin, rf_nvram.bin, ipc.bin, pwr.bin, share_info.bin
```

Requires `/vendor` to be remounted rw during the drop (the same remount
the mod does during enable; same remount `dji_sdrs_agent` does during
service start).

**Do NOT replace `bootarea.img`** — it's signed with DJI's RSA3K key and
is the chain-of-trust root. Only the five second-stage images are
encrypted-only and can be swapped.

## Safety

- Everything is reversible via `disable`. The modded dji.json lives in
  `/data/dji/mods/analog/`; bind-mount is unwound by `umount`; `analog/`
  folder is `rm -rf`'d.
- `bootarea.img` and `cmpu_pro` are never touched. The former would brick
  pigeon's signature chain; the latter would permanently lock the chip to
  production keys.
- `disable` writes `wa520` back to `pigeon_current_type` even if the
  overlay removal partly failed, so a reboot returns to stock.

## Status (2026-12-04)

Mod scaffold exists; **has not been tested with real analog firmware
blobs.** The variant-switch mechanism (milestones 1–2 in the design
note) is confirmed on hardware. The hypotheses about pigeon's
post-decryption validation (H1–H3) are still open until someone supplies
a non-stock encrypted blob or does milestone 5 (placeholder-blob
full-boot test) with a known recovery plan.
