/*
 * palette.c — the earcons and the cue queue (palette.h).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "palette.h"

#include <string.h>

/* ---- patterns ---------------------------------------------------------------------- */

/* Failsafe: three fast falling beeps — the most urgent sound in the set. */
static const cue_note p_failsafe[] = { { 3600, 10, 90 }, { 0, 0, 30 }, { 3000, 10, 90 }, { 0, 0, 30 }, { 2400, 12, 140 } };
/* RC link lost: two falling beeps, shorter than failsafe so the two are told apart. */
static const cue_note p_link[] = { { 3300, 9, 80 }, { 0, 0, 30 }, { 2700, 10, 120 } };
/* Home point locked: two rising notes (confirmation). */
static const cue_note p_home[] = { { 2600, 8, 60 }, { 0, 0, 40 }, { 3600, 8, 90 } };
/* Home point lost: the same two notes falling. */
static const cue_note p_home_lost[] = { { 3600, 8, 60 }, { 0, 0, 40 }, { 2600, 8, 90 } };
/* Rescue / RTH entered: rising then a long high tone. */
static const cue_note p_rescue[] = { { 3000, 9, 70 }, { 4200, 8, 70 }, { 0, 0, 30 }, { 4200, 10, 160 } };
/* Armed: one short low-to-mid blip. */
static const cue_note p_armed[] = { { 2400, 9, 70 } };
/* Disarmed: one falling two-note blip (clearly not the armed sound). */
static const cue_note p_disarmed[] = { { 2400, 9, 60 }, { 0, 0, 30 }, { 1800, 9, 90 } };

/* Mode enter/exit: the number of beeps is the watched mode's index + 1 (ACRO 1, ANGLE 2,
 * HORIZON 3, TURTLE 4); entry beeps are high, exit beeps low, so a mode switch is told apart
 * without looking at the screen. Four beeps at most keeps the longest pattern under 400 ms. */
static const cue_note p_enter1[] = { { 3200, 7, 50 } };
static const cue_note p_enter2[] = { { 3200, 7, 50 }, { 0, 0, 45 }, { 3200, 7, 50 } };
static const cue_note p_enter3[] = { { 3200, 7, 50 }, { 0, 0, 45 }, { 3200, 7, 50 }, { 0, 0, 45 }, { 3200, 7, 50 } };
static const cue_note p_enter4[] = { { 3200, 7, 50 }, { 0, 0, 45 }, { 3200, 7, 50 }, { 0, 0, 45 }, { 3200, 7, 50 },
                                      { 0, 0, 45 }, { 3200, 7, 50 } };
static const cue_note p_exit1[] = { { 2200, 7, 50 } };
static const cue_note p_exit2[] = { { 2200, 7, 50 }, { 0, 0, 55 }, { 2200, 7, 50 } };
static const cue_note p_exit3[] = { { 2200, 7, 50 }, { 0, 0, 55 }, { 2200, 7, 50 }, { 0, 0, 55 }, { 2200, 7, 50 } };
static const cue_note p_exit4[] = { { 2200, 7, 50 }, { 0, 0, 55 }, { 2200, 7, 50 }, { 0, 0, 55 }, { 2200, 7, 50 },
                                     { 0, 0, 55 }, { 2200, 7, 50 } };

#define LEN(a) ((int)(sizeof a / sizeof a[0]))

const cue_pattern *cue_palette(int kind) {
    static const cue_pattern table[CUE_KINDS] = {
        { p_failsafe,  LEN(p_failsafe) },
        { p_link,      LEN(p_link) },
        { p_home,      LEN(p_home) },
        { p_home_lost, LEN(p_home_lost) },
        { p_rescue,    LEN(p_rescue) },
        { p_armed,     LEN(p_armed) },
        { p_disarmed,  LEN(p_disarmed) },
        { p_enter1,    LEN(p_enter1) },
        { p_exit1,     LEN(p_exit1) },
    };
    if (kind < 0 || kind >= CUE_KINDS) return NULL;
    return &table[kind];
}

const cue_pattern *cue_event_pattern(const cue_event *e) {
    static const cue_pattern enter[CUE_MODES_MAX] = {
        { p_enter1, LEN(p_enter1) }, { p_enter2, LEN(p_enter2) },
        { p_enter3, LEN(p_enter3) }, { p_enter4, LEN(p_enter4) },
    };
    static const cue_pattern exit_[CUE_MODES_MAX] = {
        { p_exit1, LEN(p_exit1) }, { p_exit2, LEN(p_exit2) },
        { p_exit3, LEN(p_exit3) }, { p_exit4, LEN(p_exit4) },
    };
    if (!e) return NULL;
    if (e->kind == CUE_MODE_ENTER || e->kind == CUE_MODE_EXIT) {
        int m = e->mode < 0 ? 0 : e->mode >= CUE_MODES_MAX ? CUE_MODES_MAX - 1 : e->mode;
        return e->kind == CUE_MODE_ENTER ? &enter[m] : &exit_[m];
    }
    return cue_palette(e->kind);
}

unsigned cue_pattern_ms(const cue_pattern *p) {
    if (!p) return 0;
    unsigned t = 0;
    for (int i = 0; i < p->count; i++) t += p->n[i].ms + (p->n[i].duty ? 6u : 0u);
    return t;
}

/* Urgent cues may interrupt what plays; everything else waits its turn. */
static int urgent(const cue_event *e) { return e->urgent || e->kind == CUE_FAILSAFE || e->kind == CUE_LINK_LOST; }

/* Priority for ordering pending cues: lower = sooner. */
static int prio(const cue_event *e) {
    switch (e->kind) {
    case CUE_FAILSAFE: return 0;
    case CUE_LINK_LOST: return 1;
    case CUE_RESCUE: return 2;
    case CUE_HOME_LOST: return 3;
    case CUE_HOME_LOCKED: return 4;
    case CUE_DISARMED: return 5;
    case CUE_ARMED: return 6;
    case CUE_MODE_ENTER: return 7;
    case CUE_MODE_EXIT: return 8;
    default: return 9;
    }
}

/* qq->seq is read without the lock by the player thread (play() checks it between notes), so
 * every access goes through the atomic builtins. */
static void seq_bump(cue_queue *qq) { __atomic_fetch_add(&qq->seq, 1u, __ATOMIC_RELEASE); }

int cue_queue_offer(cue_queue *qq, const cue_settings *s, const cue_event *ev, uint32_t now_ms) {
    if (!qq || !ev) return 0;
    if (!qq->playing) {
        qq->playing = 1;
        qq->ev = *ev;
        seq_bump(qq);
        qq->playing_since_ms = now_ms;
        qq->playing_ms = cue_pattern_ms(cue_event_pattern(ev));
        return 1;
    }
    int pol = s ? s->queue_policy : CUE_Q_DROP;
    if (urgent(ev)) {
        /* Interrupt the current pattern and go first, whatever the policy.  The interrupted
         * cue goes back into the pending list at its priority position: kept beside the
         * pending cues under Skip and Queue (the lowest-priority one falls off when the list
         * is full), and under Replace it stays in the one slot only if it is at least as
         * important as the cue there. */
        if (pol == CUE_Q_REPLACE && qq->qn > 0) {
            if (prio(&qq->ev) <= prio(&qq->q[0])) qq->q[0] = qq->ev;
        } else {
            int keep = pol == CUE_Q_REPLACE ? 0 : qq->qn < CUE_QUEUE_MAX - 1 ? qq->qn : CUE_QUEUE_MAX - 1;
            memmove(qq->q + 1, qq->q, (size_t)keep * sizeof qq->q[0]);
            int j = 0;
            while (j < keep && prio(&qq->q[j + 1]) <= prio(&qq->ev)) j++;
            memmove(qq->q, qq->q + 1, (size_t)j * sizeof qq->q[0]);
            qq->q[j] = qq->ev;
            qq->qn = keep + 1;
        }
        qq->ev = *ev;
        seq_bump(qq);
        qq->playing_since_ms = now_ms;
        qq->playing_ms = cue_pattern_ms(cue_event_pattern(ev));
        return 1;
    }
    if (pol == CUE_Q_DROP) return 0;
    if (pol == CUE_Q_REPLACE) {
        /* Replace the newest pending cue if the new one is at least as important. */
        if (qq->qn > 0 && prio(ev) > prio(&qq->q[qq->qn - 1])) return 0;
        if (qq->qn == 0) {
            qq->q[0] = *ev;
            qq->qn = 1;
        } else {
            qq->q[qq->qn - 1] = *ev;
        }
        return 0;
    }
    /* CUE_Q_APPEND: keep the queue sorted by priority, drop the least important when full.
     * A full queue overwrites its worst slot, so the new cue is bubbled up from that slot. */
    int at;
    if (qq->qn >= CUE_QUEUE_MAX) {
        int worst = 0;
        for (int i = 1; i < qq->qn; i++) if (prio(&qq->q[i]) > prio(&qq->q[worst])) worst = i;
        if (prio(ev) >= prio(&qq->q[worst])) return 0;
        at = worst;
    } else {
        at = qq->qn++;
    }
    qq->q[at] = *ev;
    for (int i = at; i > 0 && prio(&qq->q[i]) < prio(&qq->q[i - 1]); i--) {
        cue_event t = qq->q[i]; qq->q[i] = qq->q[i - 1]; qq->q[i - 1] = t;
    }
    return 0;
}

int cue_queue_next(cue_queue *qq, uint32_t now_ms) {
    if (!qq) return 0;
    if (qq->playing) return 0;   /* not done yet */
    if (qq->qn <= 0) return 0;
    qq->ev = qq->q[0];
    memmove(qq->q, qq->q + 1, (size_t)(qq->qn - 1) * sizeof qq->q[0]);
    qq->qn--;
    qq->playing = 1;
    seq_bump(qq);
    qq->playing_since_ms = now_ms;
    qq->playing_ms = cue_pattern_ms(cue_event_pattern(&qq->ev));
    return 1;
}

void cue_queue_finish(cue_queue *qq, uint32_t now_ms) {
    (void)now_ms;
    if (qq) qq->playing = 0;
}
