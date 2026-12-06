# analog — pigeon SDR firmware-swap loader (experimental)

> **Status 2026-12-05 PM.** Static RE of the goggles AP binary found **no
> raw-IQ interface visible on stock firmware** — pigeon only exposes
> already-demodulated digital video over USB, and there's no AP-side tuning
> code (it's all forwarded to pigeon over DUML). That means Visor's approach
> is one of: (a) pigeon-side firmware mod — which is exactly what this
> installer enables, (b) a hidden dump channel we can flip via a config
> override, or (c) something weirder. Tomorrow's hardware probes narrow it
> down. Until then, **this mod is potentially the right tool**, not a
> parallel-path investigation. See `docs/analog-fw-swap.md`.

Installer side only. This mod lets third-party SDR firmware run on the
Goggles 3 pigeon chip by repurposing an existing SDR variant slot in
`/vendor/modem_firmware/sparrow2/` with user-supplied `.img` files.

**This mod ships no payload.** You supply the encrypted `.img` files
that pigeon's hardware decrypt engine accepts. Without working blobs
this mod backs up and restores stock files only — a no-op pigeon-side.

See [`docs/analog-fw-swap.md`](../../docs/analog-fw-swap.md) for the
design note. Full hardware analysis lives at
`dji-research/goggles3-analog/FINDINGS.md` (gitignored).

## Why approach B (repurpose a slot)

Approach A (bind-mount a modded `/system/etc/dji.json` to add a new
`"analog"` variant) **does not work on Goggles 3.** `/system` is
dm-verity-verified; the kernel returns `EINVAL` on any `MS_BIND`
targeting a dm-verity mount, even from a permissive context. Confirmed
on hardware 2026-12-04.

Approach B avoids `/system` entirely: pick an existing variant the user
doesn't need (default `wa530`, which is a DJI Avata 2 variant), back up
its files, replace them with user blobs, point `pigeon_current_type`
at that slot. Fully reversible.

## How it works

Three subcommands, invoked from the goggles menu:

- **Analog FPV: enable** — back up `/vendor/modem_firmware/sparrow2/wa530/`
  to `/data/dji/mods/analog/backup/wa530/`. For every `.img` file the user
  dropped in `/data/dji/mods/analog/custom/`, overwrite the matching file
  in `wa530/`. Write `wa530` to `/cali/sdr/nvram/pigeon_current_type`.
  Toggle `dji.sdrs_agent_service` so the service re-reads the variant
  pointer and re-links the top-level sparrow2 files.
- **Analog FPV: disable** — restore every `wa530/*.img` from backup, write
  `wa520` to `pigeon_current_type`, toggle the service.
- **Analog FPV: status** — print `pigeon_current_type`, which slot is
  active (if any), and how many of the 5 swappable files the user has
  dropped in `/data/dji/mods/analog/custom/`.

**Pigeon is only re-flashed on full OS boot.** Service-restart just
re-links files. Reboot the goggles after `enable` to actually load the
user-supplied firmware onto the chip.

## Supplying your own firmware

Drop custom `.img` files at:

```
/data/dji/mods/analog/custom/ap.img       # second-stage: your code
/data/dji/mods/analog/custom/cp.img
/data/dji/mods/analog/custom/dsp.img
/data/dji/mods/analog/custom/l1c.img
/data/dji/mods/analog/custom/scp.img
```

Then run `enable`. Only the five second-stage images are swappable;
`bootarea.img` (signed chain-of-trust root), `rf_nvram.bin`,
`cp_nvram.bin`, `ipc.bin`, `pwr.bin`, and `share_info.bin` stay stock.

**Do NOT** replace `bootarea.img` or anything with `cmpu_pro` / `cmpu_kdr`
in its name. Those would brick pigeon's signature chain or permanently
lock the chip.

## Verified on hardware (2026-12-04)

Full enable → inode-check → disable cycle on Goggles 3 fw 01.00.1600:
backup of wa530 captured, top-level `/vendor/modem_firmware/sparrow2/*.img`
hardlinks flipped to wa530's inodes (205/206/208/210/213), disable
restored to wa520 inodes (183/184/186/188/191), goggles stayed healthy
throughout. Without custom blobs the backup and restore are over the
same bytes — safe no-op.

**Hypothesis NOT yet validated**: pigeon's acceptance of a custom
encrypted blob (H1 in the design note). Needs a user with working blobs
to test.

## Slot choice

The default slot is `wa530`. Override with `enable <other-slot>`. Valid
names come from the 9 `support_type` entries in `/system/etc/dji.json`:
`wa520`, `wa233`, `wa140`, `wm1695`, `wa521`, `za530_lite`, `za530_pro`,
`wa020`, `wa530`. Picking the user's own drone's slot will break pairing
with that drone until disable.
