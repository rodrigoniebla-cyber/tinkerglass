/*
 * facts.h — turn an OSD character-grid snapshot into the facts the cue engine watches.
 *
 * Betaflight and INAV write a handful of tokens into the character grid that say something
 * discrete happened: a flight mode name (ACRO, ANGL, HOR, TURT...), a warning (!FS!, FAILSAFE,
 * FAIL SAFE, RXLOSS, BADRX, RC RX LINK LOST), whether the craft is armed (ARMED / DISARMED /
 * READY), and whether a home point is locked (Betaflight's HOME distance element: symbol 0x11
 * directly followed by a digit).  Nothing continuous (voltage, current, altitude, timers,
 * RSSI value) is read here: voltage sag during freestyle must never sound a cue.
 *
 * Transient screens (arm splash, post-disarm stats) replace the normal OSD and are flagged
 * `overlay`: the cue engine then trusts only `armed` from that frame and holds every other
 * fact.  details and the exact token lists: facts.c.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef AUDIO_COPILOT_FACTS_H
#define AUDIO_COPILOT_FACTS_H

#include <stdint.h>

#include "osc.h"

/* Watched flight modes, in the order of the config mask and the mode cue's blip count:
 * 0 ACRO, 1 ANGLE, 2 HORIZON, 3 TURTLE. */
#define FACTS_MODES_MAX 4
extern const char *const facts_mode_name[FACTS_MODES_MAX];

/* armed is tri-state: the OSD often says nothing about it (flymode text is drawn armed and
 * disarmed alike; the DISARMED/READY elements are off unless the user enables them). */
enum { FACTS_ARMED_UNKNOWN = -1, FACTS_ARMED_NO = 0, FACTS_ARMED_YES = 1 };

typedef struct {
    int8_t armed;           /* FACTS_ARMED_* */
    uint8_t mode_mask;      /* bit i: watched mode i is the one the mode text shows */
    uint8_t rescue;         /* rescue / RTH: RESC, N-RESC, RTH, WRTH */
    uint8_t failsafe;       /* !FS!, FAILSAFE, FAIL SAFE */
    uint8_t link_lost;      /* RXLOSS, BADRX, RC RX LINK LOST */
    uint8_t home;           /* a home point is locked (BF: 0x11 then a digit, same row) */
    uint8_t overlay;        /* an arm splash or stats screen covers the normal OSD */
} osc_facts;

/* Read one snapshot.  Returns 1 when the grid is present and any fact is set (armed known,
 * a mode bit, rescue, failsafe, link_lost, home or overlay), 0 otherwise. */
int facts_read(const osc_grid *g, osc_facts *f);

#endif
