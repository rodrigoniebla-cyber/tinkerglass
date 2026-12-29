/*
 * cues.h — the cue engine: which flight state the OSD shows, and which earcons/cues it asks for.
 *
 * Only events that are really worth a sound cue: the OSD text is read as facts (armed, flight
 * mode, rescue/RTH, failsafe, link loss, home point locked; facts.h), every fact is de-bounced,
 * and a cue fires only when a fact CHANGES in a way that matters.  Voltage, RSSI, altitude,
 * timers and other continuous values never produce a cue.
 *
 * Rules the engine implements on top of the de-bounce:
 *  - the first snapshot only seeds the state (a mid-flight attach is not an event);
 *  - an absent grid (no OSD session) drops the history; the next grid seeds again;
 *  - armed is tri-state: an unknown reading holds and clears any candidate, and the first
 *    known value after reset is adopted silently once it holds for `verify_polls` polls;
 *  - a frame flagged `overlay` (arm splash, stats screen) only feeds `armed`; every other fact
 *    is held at its de-bounced value, so the screen that hides the mode text or the home
 *    distance never sounds mode-exit or home-lost;
 *  - failsafe and link loss are urgent: they ignore the quiet gap and interrupt playback.
 *
 * Pure logic, no device calls: the preload feeds it grids and plays the cues; the host tests
 * feed it fabricated grids.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef AUDIO_COPILOT_CUES_H
#define AUDIO_COPILOT_CUES_H

#include <stdint.h>

#include "osc.h"

/* Order is the queue priority (lower first); CUE_KINDS is the count. */
enum cue_kind {
    CUE_FAILSAFE = 0,     /* FAILSAFE appears */
    CUE_LINK_LOST,        /* RC link gone (RXLOSS / BADRX / RC RX LINK LOST) */
    CUE_HOME_LOCKED,      /* a home point became locked */
    CUE_HOME_LOST,        /* a home point was lost */
    CUE_RESCUE,           /* rescue / RTH entered (GPS rescue, INAV RTH) */
    CUE_ARMED,            /* armed (from a known disarmed) */
    CUE_DISARMED,         /* disarmed (from a known armed, not by a failsafe) */
    CUE_MODE_ENTER,       /* a watched flight mode was entered */
    CUE_MODE_EXIT,        /* ... and left */
    CUE_KINDS
};

typedef struct {
    int kind;             /* enum cue_kind */
    int mode;             /* for CUE_MODE_ENTER / CUE_MODE_EXIT: index into the watched-mode list */
    int urgent;           /* 1: may interrupt whatever is playing */
} cue_event;

/* ---- cue queue: what to do when a cue is asked for while one plays --------------- */
enum cue_queue_policy {
    CUE_Q_REPLACE = 0,    /* the newest cue of equal/higher priority replaces the pending one */
    CUE_Q_APPEND,         /* queue behind the current one, bounded */
    CUE_Q_DROP            /* drop a cue that arrives while one plays */
};

/* ---- settings the engine honours -------------------------------------------------- */
#define CUE_MODES_MAX 4
typedef struct {
    int enabled;                       /* the master switch */
    int mode_mask;                     /* bit i: watch watched-mode i (CUE_MODES_MAX bits) */
    int home_lock;                     /* cue when a home point locks and when it is lost */
    int home_duplicate_s;              /* no repeated home-locked cue within this many seconds */
    int quiet_s;                       /* minimum gap between non-urgent cues (0 = none) */
    int queue_policy;                  /* enum cue_queue_policy */
    int armed_cues;                    /* armed/disarmed cues */
    int failsafe_linger_s;             /* reserved; unused */
    int verify_polls;                  /* polls a fact must hold before it counts (de-bounce) */
} cue_settings;

/* ---- per-state tracker (plain data; reset with cue_reset) -------------------------- */
typedef struct {
    int8_t armed;                      /* de-bounced, tri-state like osc_facts.armed */
    int8_t arm_cand;                   /* candidate value (FACTS_ARMED_UNKNOWN: none) */
    uint8_t arm_count;
    uint8_t modes;                     /* de-bounced, bit mask */
    uint8_t mode_cand;
    uint8_t mode_count;
    uint8_t rescue;                    /* de-bounced */
    uint8_t rescue_cand;
    uint8_t rescue_count;
    uint8_t failsafe;                  /* de-bounced */
    uint8_t failsafe_cand;
    uint8_t failsafe_count;
    uint8_t link_lost;                 /* de-bounced */
    uint8_t link_cand;
    uint8_t link_count;
    uint8_t home;                      /* de-bounced */
    uint8_t home_cand;
    uint8_t home_count;

    uint32_t last_gen;                 /* generation of the grid last evaluated */
    int have_prev;                     /* a previous grid exists */
    int seed_rest;                     /* the seed frame was an overlay: the other facts seed next */
    int last_armed;                    /* FACTS_ARMED_* as of the last evaluated frame */
    int last_rescue;
    int last_failsafe;
    int last_home;
    uint32_t last_mode_mask;
    uint32_t last_cue_ms;              /* when the last cue was emitted (mark_played) */
    int have_cue;
    uint32_t last_home_ms;             /* when the last home-locked cue was emitted */
    int have_home;
    uint64_t total_frames;             /* diagnostics */
} cue_state;

/* Name of a cue kind, for logs and tests; NULL past CUE_KINDS. */
const char *cue_kind_name(int kind);
/* Name of watched mode i (0-based); NULL past FACTS_MODES_MAX. */
const char *cue_mode_name(int mode);

void cue_reset(cue_state *st, const cue_settings *s);
/* Evaluate `g` at monotonic time now_ms.  Returns the number of cues written to
 * out[0..max-1] (may be 0).  A grid with the same gen as the last evaluation is ignored
 * (returns 0).  An absent grid (!g->present) resets the history and returns 0. */
int cue_evaluate(cue_state *st, const cue_settings *s, const osc_grid *g, uint32_t now_ms,
                 cue_event *out, int max);
/* Record that a cue was actually played (for the quiet gap and repeat rules). */
void cue_mark_played(cue_state *st, const cue_event *e, uint32_t now_ms);

#endif
