# Audio Co-pilot (`audio_copilot`)

Buzzer cues for the flight events that are worth a sound, read from the flight controller's own
OSD: the goggles already draw the Betaflight / INAV character grid, and this mod listens to it.
Settings: More → tinkerglass → Mods → Audio Co-pilot (the mod's page, from the console's Mods
list row).

**Only discrete, trigger-worthy changes cue.** Voltage, current, altitude, timers and RSSI
values are never read: a voltage sag during freestyle is not an event and must never make a
sound.

| Cue | When | Sound |
|---|---|---|
| Armed | the craft arms | one short blip |
| Disarmed | the craft disarms (not when a failsafe or link loss caused it) | falling two-note blip |
| Mode enter | a watched mode becomes the active one: ACRO, ANGLE, HORIZON, TURTLE | 1–4 high beeps, one per mode (ACRO 1, ANGLE 2, HORIZON 3, INAV TURTLE 4) |
| Mode exit | the watched mode you were in is left | 1–4 low beeps, same count |
| Home point locked | Betaflight's GPS Home Distance element shows a distance | two rising notes |
| Home point lost | ... and it goes back to the dash | two falling notes |
| Rescue / RTH | Betaflight GPS rescue (`RESC`, `N-RESC`) or INAV RTH (`RTH`, `WRTH`, "STARTING RTH") | rising then a long high tone |
| Failsafe | `!FS!`, `FAILSAFE`, `FAIL SAFE` | three fast falling beeps (urgent: interrupts) |
| RC link lost | `RXLOSS`, `BADRX`, INAV `RC RX LINK LOST` / `NO RC LINK` | two falling beeps (urgent: interrupts) |

Which of these sound is up to you (config): the mode cues are off for HORIZON by default,
ACRO, ANGLE and TURTLE are on; armed/disarmed, home point, failsafe, link lost and rescue are
always on (one switch each for the first two groups).

## On the flight controller

The mod reads what the FC writes, so the elements have to be enabled in the FC's OSD tab:

- **Flymode** – required. It is the mode text (`ACRO`, `ANGL`, `HOR `, `AIR `, `RESC`, `!FS!`,
  INAV `TURT`, `RTH `, `WRTH`). With it off there is no mode cue, no rescue cue and the ACRO /
  AIR / ANGLE / HORIZON / TURTLE detection is blind.
- **Warnings** – on by default in Betaflight. It shows `!FS!`/`FAIL SAFE`, `RXLOSS`, `BADRX`,
  and the arming-disabled reasons. The mod never cues the arming-disabled reasons (that is why
  the word `ANGLE` there never means ANGLE mode).
- **Disarmed** (Betaflight) or the arm switch's modes – optional but recommended: it gives the
  mod a known "disarmed" reading, so the armed and disarmed cues are reliable. Without it the
  mod still knows the state from the post-arm splash and post-disarm stats screen.
- **GPS Home Dist** – the `0x11` symbol the mod reads for the home-point cue.

INAV works with the same elements (Flymode, Messages, the stats screen). INAV caveats below.

## What the mod does with odd screens

- **Arm splash** (Betaflight's centred `ARMED`, ~0.5 s; INAV's `! ARMED !` screen, 1.5 s) and
  the **post-disarm stats screen** (`--- STATS ---` on Betaflight, on by default for up to 60 s;
  `*** STATS` / `DISARMED BY` on INAV, 60 s) cover the normal OSD. On those frames the mod
  trusts only the armed state: the mode text and home distance disappearing behind the stats
  screen never cues "mode exit" or "home lost", and INAV's `DISARMED BY : FAILSAFE` line never
  cues a failsafe.
- **INAV home point**: INAV's Home Dist element shows the home symbol with a number even
  without a home fix (and pads it with spaces), so the home-point-locked cue is Betaflight
  only. On INAV the home-point cue stays silent.
- **TURTLE** exists on INAV only; Betaflight has no TURTLE mode, so that switch does nothing on
  Betaflight. ACRO on Betaflight includes `AIR ` (airmode).
- **Both flight controllers**: the mod re-checks every reading for `verify_polls` polls
  (default 2) before it counts, so one-frame redraws do not cue.

## Queue and timing

- **Quiet gap** (`quiet_s`, default 2 s): non-urgent cues that arrive inside the gap are dropped
  (they are not late news). Failsafe and link loss ignore it and interrupt whatever is
  playing.
- **When events pile up**: *Skip* drops a cue that arrives while another plays; *Replace* lets
  a newer pending cue take the single pending slot; *Queue* keeps up to four pending cues in
  priority order. Urgent cues (failsafe, link lost) always go first, whatever the policy: the
  interrupted cue goes back into the pending list at its priority position (under *Replace* it
  keeps the one slot only if it is at least as important as the cue already there).
- **Home cue repeat** (`home_duplicate_s`, default 30 s): the home-point-locked cue is not
  repeated more often than this (a home point that flickers at arm time stays quiet).
- **Cue duty** (`volume`, default 9 %, range 2–18 %): the duty cycle of the notes; the piezo
  is loudest around 50 % and stock clicks are 8 %. Values above 9 % get louder, capped at 18 %.

## Interaction with the Sounds mod

The Sounds mod's **Apply to all sounds** setting (on by default) scales every note DJI's
buzzer player plays by its volume, Audio Co-pilot's notes included, and mutes them when its
melody is Off. Turn that setting off there if you want Audio Co-pilot's cues always at their
own level.

## Status

The mod is alpha: the cue engine and the OSD token rules are covered by the host tests
(`test/cues.test.ts`), the preload's OSD capture follows the Betaflight/INAV DisplayPort view
data as verified on firmware **01.00.1600** only. It has **not been run on goggles yet** — try
it at your own risk and report what you see from the tinkerglass log (`./tg logs --mod=audio_copilot`).

How it works: the preload wraps `DuDisplayPortView_decodeBF`, `_decodeINAV` and `__Done` in
`dji_glasses` to copy the character grid the FC just sent after each decode, turns it into the
facts above (`facts.c`), de-bounces them (`cues.c`) and plays the earcons (`palette.c`) on its
own thread through DJI's `BuzzerManager::playBack`, the route [Sounds](../sounds) uses. The UI
thread only copies the grid under a try-lock.

SPDX-License-Identifier: AGPL-3.0-or-later
