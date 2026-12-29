/*
 * cues.c — the cue engine (cues.h): de-bounce OSD facts, emit a cue on a meaningful change.
 *
 * Only discrete state changes become cues; a steady reading never repeats.  Every fact
 * must hold for `verify_polls` polls before it counts and its opposite must hold the same
 * before it "clears", so a one-frame OSD redraw glitch cannot sound a cue.  The queue and
 * quiet-gap rules keep cues from piling up; failsafe/link-lost are urgent and ignore the gap.
 *
 * Two OSD quirks shape the engine.  `armed` is tri-state: the OSD often shows no armed
 * indicator, so an UNKNOWN reading holds the last known value and the first known value
 * after reset is adopted without a cue once it has held for `verify_polls` polls.  An
 * overlay screen (arm splash, post-disarm stats)
 * replaces the normal OSD text, so only `armed` is read from it: every other fact is fed its
 * own committed value and holds, which keeps the screen that hides the mode text or the
 * home distance from sounding mode-exit or home-lost.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "cues.h"

#include <string.h>

#include "facts.h"

const char *cue_kind_name(int kind) {
    switch (kind) {
    case CUE_FAILSAFE: return "failsafe";
    case CUE_LINK_LOST: return "link lost";
    case CUE_HOME_LOCKED: return "home locked";
    case CUE_HOME_LOST: return "home lost";
    case CUE_RESCUE: return "rescue / RTH";
    case CUE_ARMED: return "armed";
    case CUE_DISARMED: return "disarmed";
    case CUE_MODE_ENTER: return "mode enter";
    case CUE_MODE_EXIT: return "mode exit";
    default: return NULL;
    }
}

const char *cue_mode_name(int mode) {
    if (mode < 0 || mode >= FACTS_MODES_MAX) return NULL;
    return facts_mode_name[mode];
}

/* One de-bounced bit. Returns 1 on a committed change, 0 on none, -1 on the first seed. */
static int debounce_u8(uint8_t *cur, uint8_t *cand, uint8_t *count, int raw, int polls, int seed) {
    if (seed) { *cur = (uint8_t)raw; *cand = (uint8_t)raw; *count = 0; return -1; }
    if (raw == *cur) { *cand = (uint8_t)raw; *count = 0; return 0; }
    if (raw != *cand) { *cand = (uint8_t)raw; *count = 1; }
    else if (*count < 255) (*count)++;
    if (*count >= polls) { *cur = *cand; *count = 0; return 1; }
    return 0;
}

/* Tri-state armed de-bounce.  UNKNOWN (no armed indicator on screen) carries no
 * information: it resets the candidate and neither changes the value nor advances it.  A
 * first known value after reset (seed was UNKNOWN) must hold for the same `polls` as any
 * other reading, then is adopted silently: one glitch frame of the arm splash must not
 * lock in "armed".  Returns 1 on a committed 0<->1 change, 0 on none, -1 on the seed, -2
 * when the first known value is adopted. */
static int debounce_arm(int8_t *cur, int8_t *cand, uint8_t *count, int raw, int polls, int seed) {
    if (seed) { *cur = (int8_t)raw; *cand = (int8_t)raw; *count = 0; return -1; }
    if (raw == FACTS_ARMED_UNKNOWN) { *cand = FACTS_ARMED_UNKNOWN; *count = 0; return 0; }
    if (raw != *cand) { *cand = (int8_t)raw; *count = 1; }
    else if (*count < 255) (*count)++;
    if (*count < polls) return 0;
    *count = 0;
    if (*cur == FACTS_ARMED_UNKNOWN) { *cur = *cand; return -2; }
    if (*cand == *cur) return 0;
    *cur = *cand;
    return 1;
}

void cue_reset(cue_state *st, const cue_settings *s) {
    (void)s;
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->armed = FACTS_ARMED_UNKNOWN;
    st->arm_cand = FACTS_ARMED_UNKNOWN;
    st->last_armed = FACTS_ARMED_UNKNOWN;
}

static int is_urgent(int kind) { return kind == CUE_FAILSAFE || kind == CUE_LINK_LOST; }

static void emit(cue_event *out, int max, int *n, int kind, int mode) {
    if (*n >= max) return;
    out[*n].kind = kind;
    out[*n].mode = mode;
    out[*n].urgent = (uint8_t)is_urgent(kind);
    (*n)++;
}

int cue_evaluate(cue_state *st, const cue_settings *s, const osc_grid *g, uint32_t now_ms,
                 cue_event *out, int max) {
    if (!st || !s || !g || !out || max <= 0) return 0;

    /* No OSD session: drop the history.  The next present grid seeds again and emits nothing,
     * so the absent gap is never read as facts going away. */
    if (!g->present) {
        st->have_prev = 0;
        st->seed_rest = 0;
        return 0;
    }
    if (st->have_prev && g->gen == st->last_gen) return 0;
    st->last_gen = g->gen;
    int seed = !st->have_prev;
    st->have_prev = 1;
    st->total_frames++;

    int polls = s->verify_polls > 0 ? (s->verify_polls > 255 ? 255 : s->verify_polls) : 1;
    osc_facts f;
    facts_read(g, &f);
    int n = 0;

    /* An overlay frame's zeroed facts mean "not on screen", not "gone": only armed is taken
     * from it.  Feeding each other fact its own committed value makes the de-bounce see
     * "no change" (candidate and count reset), so the fact holds.  When the very first frame
     * after a reset is an overlay, only armed is there to seed: the rest seed on the next
     * normal frame (seed_rest) and that frame emits only what armed did, so the screen behind
     * the overlay is not cued as newly entered. */
    int ov = f.overlay != 0;
    int oseed = !ov && (seed || st->seed_rest);
    int ch_fs = debounce_u8(&st->failsafe, &st->failsafe_cand, &st->failsafe_count,
                            ov ? (seed ? 0 : st->failsafe) : f.failsafe, polls, oseed);
    int ch_ll = debounce_u8(&st->link_lost, &st->link_cand, &st->link_count,
                            ov ? (seed ? 0 : st->link_lost) : f.link_lost, polls, oseed);
    int ch_rs = debounce_u8(&st->rescue, &st->rescue_cand, &st->rescue_count,
                            ov ? (seed ? 0 : st->rescue) : f.rescue, polls, oseed);
    int ch_ho = debounce_u8(&st->home, &st->home_cand, &st->home_count,
                            ov ? (seed ? 0 : st->home) : f.home, polls, oseed);
    int ch_mo = debounce_u8(&st->modes, &st->mode_cand, &st->mode_count,
                            ov ? (seed ? 0 : st->modes) : f.mode_mask, polls, oseed);
    int ch_ar = debounce_arm(&st->armed, &st->arm_cand, &st->arm_count, f.armed, polls, seed);

    if (seed) {   /* seed only: first reading emits nothing (a mid-flight start is not an event) */
        st->seed_rest = ov ? 1 : 0;
        st->last_armed = st->armed;
        st->last_rescue = st->rescue;
        st->last_failsafe = st->failsafe;
        st->last_home = st->home;
        st->last_mode_mask = st->modes;
        return 0;
    }
    if (!ov) st->seed_rest = 0;   /* the other facts are seeded by now */

    /* ---- the quiet gap (urgent cues bypass it) ---- */
    int gap_ok = s->quiet_s <= 0 || !st->have_cue ||
                 now_ms - st->last_cue_ms >= (uint32_t)s->quiet_s * 1000u;

    /* Failsafe first (urgent): rising edge. */
    if (ch_fs > 0 && st->failsafe) emit(out, max, &n, CUE_FAILSAFE, -1);
    /* Link loss (urgent): rising edge. */
    if (ch_ll > 0 && st->link_lost) emit(out, max, &n, CUE_LINK_LOST, -1);

    if (ch_rs > 0 && st->rescue && gap_ok) emit(out, max, &n, CUE_RESCUE, -1);

    /* Home: locked on rising edge (rate-limited by home_duplicate_s), lost on falling edge. */
    if (ch_ho > 0 && s->home_lock) {
        if (st->home) {
            if (!st->have_home || now_ms - st->last_home_ms >= (uint32_t)s->home_duplicate_s * 1000u)
                emit(out, max, &n, CUE_HOME_LOCKED, -1);
        } else {
            emit(out, max, &n, CUE_HOME_LOST, -1);
        }
    }

    /* Armed / disarmed: only a committed 0<->1 change of known values cues; a silent adoption
     * (ch_ar == -2) just updates last_armed below.  A disarm caused by failsafe/link-loss is
     * not a separate "disarmed" cue. */
    if (ch_ar == 1 && s->armed_cues) {
        if (st->armed == FACTS_ARMED_YES && st->last_armed != FACTS_ARMED_YES)
            emit(out, max, &n, CUE_ARMED, -1);
        else if (st->armed == FACTS_ARMED_NO && st->last_armed == FACTS_ARMED_YES &&
                 !st->failsafe && !st->link_lost)
            emit(out, max, &n, CUE_DISARMED, -1);
    }

    /* Watched modes: per-bit edge, only for bits the settings watch. */
    if (ch_mo > 0) {
        for (int i = 0; i < FACTS_MODES_MAX && i < 8; i++) {
            int bit = 1 << i;
            if (!(s->mode_mask & bit)) continue;
            int was = (st->last_mode_mask & (uint32_t)bit) != 0, is = (st->modes & (uint32_t)bit) != 0;
            if (was == is) continue;
            if (is) emit(out, max, &n, CUE_MODE_ENTER, i);
            else emit(out, max, &n, CUE_MODE_EXIT, i);
        }
    }

    /* Drop non-urgent cues when the quiet gap is not met (they are not late news). */
    if (!gap_ok && n > 0) {
        int k = 0;
        for (int i = 0; i < n; i++)
            if (out[i].urgent) out[k++] = out[i];
        n = k;
    }

    st->last_armed = st->armed;
    st->last_rescue = st->rescue;
    st->last_failsafe = st->failsafe;
    st->last_home = st->home;
    st->last_mode_mask = st->modes;
    return n;
}

void cue_mark_played(cue_state *st, const cue_event *e, uint32_t now_ms) {
    if (!st || !e) return;
    st->last_cue_ms = now_ms;
    st->have_cue = 1;
    if (e->kind == CUE_HOME_LOCKED) {
        st->last_home_ms = now_ms;
        st->have_home = 1;
    }
}
