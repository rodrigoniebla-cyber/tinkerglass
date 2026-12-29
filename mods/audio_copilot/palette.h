/*
 * palette.h — the earcons: one short note pattern per cue, and the queue that keeps them apart.
 *
 * Notes are (frequency Hz, duty %, ms) in the range the goggles' piezo buzzer is designed for
 * (mods/sounds/patterns.h: loudest near 2.7 kHz, audible from ~1.5 kHz up, duty at most 18 %).
 * They are played through DJI's BuzzerManager::playBack on our own thread; the pattern's
 * frequencies rise for good news, fall for bad news, and quick triplets mean "pay attention".
 *
 * The queue holds the playing pattern plus up to CUE_QUEUE_MAX pending ones, kept sorted by
 * priority (lower prio() first; ties first-in first-out).  Urgent cues (failsafe, link lost)
 * interrupt the current pattern whatever the policy and go first; the other cues wait, are
 * dropped, or replace a lower-priority pending one.  No more than CUE_QUEUE_MAX cues are kept
 * pending.
 *
 * Pure logic (no device calls), so the host tests drive it directly.  SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef AUDIO_COPILOT_PALETTE_H
#define AUDIO_COPILOT_PALETTE_H

#include "cues.h"

typedef struct {
    unsigned short hz;
    unsigned char duty;     /* percent; 0 = rest */
    unsigned short ms;
} cue_note;

typedef struct {
    const cue_note *n;
    int count;
} cue_pattern;

/* Every cue has one pattern. Indexed by enum cue_kind. */
const cue_pattern *cue_palette(int kind);
/* The pattern for a whole event: cue_palette(e->kind), except that mode enter/exit carry the
 * mode's beep count (cue_event.mode). */
const cue_pattern *cue_event_pattern(const cue_event *e);

/* ---- queue -------------------------------------------------------------------------- */
#ifndef CUE_QUEUE_MAX
#define CUE_QUEUE_MAX 4
#endif

typedef struct {
    cue_event ev;
    int playing;
    uint32_t seq;              /* bumped whenever the playing event changes (a new one, or an interrupt);
                                * touched only with the __atomic builtins: the player reads it unlocked */
    uint32_t playing_since_ms; /* informational: when the playing pattern started ... */
    uint32_t playing_ms;       /* ... and its estimated duration (the player ends it and calls next) */
    cue_event q[CUE_QUEUE_MAX];   /* pending, sorted by priority (lowest first) */
    int qn;
} cue_queue;

/* Estimated duration in ms of a pattern (notes + DJI's ~6 ms switching around each). */
unsigned cue_pattern_ms(const cue_pattern *p);

/* Offer one cue at time now_ms.  Returns 1 when ev is (or replaces) the playing cue, 0 when it
 * was queued or dropped. */
int cue_queue_offer(cue_queue *qq, const cue_settings *s, const cue_event *ev, uint32_t now_ms);
/* Called once the playing pattern has ended (the player returns from it, or it was cut off):
 * pops the next pending cue into playing.  Returns 1 when one started, 0 when idle. */
int cue_queue_next(cue_queue *qq, uint32_t now_ms);
/* Called when the player stopped playing the current cue (finished, or cut off by a failure). */
void cue_queue_finish(cue_queue *qq, uint32_t now_ms);

#endif
