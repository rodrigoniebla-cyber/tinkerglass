# Third-party notices — mods/analog

This mod drives **OpenDJI** by LAP87, used under the MIT License.

- **Project:** https://github.com/LAP87/OpenDJI
- **License:** MIT (see [`third_party/opendji/LICENSE`](third_party/opendji/LICENSE))
- **What is included here:**
  - `tools/opendji/*` — the prebuilt tools this mod runs on the goggles and
    from a PC: `s2_usb3_ctl`, `s2_sdr_daemon`, `die_probe`,
    `s2_ap_hook_g3.bin` (the G3 / fw-1400 Sparrow2 AP hook), and the host
    scripts `s2_ap_bringup.py`, `sparrow2_lk_dump.py`.
  - `tools/opendji/src/*` — their sources, for audit and rebuild:
    `s2_ap_hook.c`, `s2_sdr_daemon.c`, `fm_cvbs_demod.c`,
    `s2_usb3_ctl.c`, `s2_sdr_agent.c`, `die-usb/die_probe.c`,
    `test_fm_cvbs.c`, and the linker scripts.
- **What was built from that source:**
  - the Sparrow2 AP hook (volatile Cortex-M7 code at ITCM `0x00051000`, MPU R12
    SHARERAM mapping, TXDFE/CP safety fence);
  - the `s2_sdr_daemon` + `fm_cvbs_demod.c` FM-CVBS demodulator;
  - the `die_probe` usbfs loader and the `s2_usb3_ctl` USB3 client.
- **How used:** `tools/stage.sh` pushes the prebuilt tools to
  `/data/local/tmp/` and `/data/local/tmp/odji/`; `s2_ap_bringup.py` loads the
  hook from a PC. The mod's own code (`bridge/analog_bridge.c`,
  `bridge/analog_view.c`) is AGPL-3.0-or-later.

OpenDJI's MIT notice must travel with any redistribution of their code or
binaries — it does, in [`third_party/opendji/LICENSE`](third_party/opendji/LICENSE).

> Scope/safety (from OpenDJI's README): strictly for personally owned
> hardware, receive-only (TXDFE hard-blocked), interoperability/repair.
