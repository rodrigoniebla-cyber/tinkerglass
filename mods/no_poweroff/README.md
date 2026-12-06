# No idle power-off

Holds a Linux PM wake-lock while on, so the goggles do not turn themselves off
after a few minutes with no input. Useful during long reviews or demos where
you walk away from the goggles for a bit and do not want to lose the session.

## Safety carve-outs

The wake-lock only blocks the Android **idle-suspend** path. These shutdowns
still fire while the mod is on:

- Thermal cutoff (`/sys/class/thermal/*` watchers, kernel `pm_power_off`)
- Low-battery emergency (`/sys/class/power_supply/*` watchers)
- Kernel panic
- An explicit power-off (`tgd power off`, `Power` request on the control link)

The mod touches two sysfs files only: writes `tinkerglass_no_poweroff` to
`/sys/power/wake_lock` when turned on and the same name to
`/sys/power/wake_unlock` when turned off. It writes nothing under `/system`
or `/vendor`.

## How to use

- **On the goggles:** More → tinkerglass → *No idle power-off: on* / *off*.
  *Status* logs whether the lock is currently held.
- **From the host:** `./tg config no_poweroff enabled=1` sets the boot
  default; the mod reads it in `tg_mod_init` and acquires the lock then.
  `./tg config no_poweroff enabled=0` does the reverse. A live change via
  the web app is picked up through `tg_mod_changed`.

## Not yet validated on hardware

- Whether `dji_services` (or the UI's SELinux domain the loader inherits)
  has `write` on `/sys/power/wake_lock` under enforcing. First run may need
  `./tg start --permissive`; see [docs/safety.md](../../docs/safety.md).
- Whether the goggles' idle-off path is Android's PM suspend (which this
  mod blocks) or a DJI-only timer in `dji_glasses` (which it does not).
  Long-press of the power button is **not** blocked by this mod — that
  path is above libc and needs a separate RE pass.
