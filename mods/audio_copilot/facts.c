/*
 * facts.c — the OSD token lists for Betaflight / INAV (facts.h).
 *
 * Everything here is matching on the raw character grid: printable cells are ASCII, the rest
 * are symbol codes the FC put there (0x11 is the home symbol on both stacks).  Rules, each
 * one chosen because the plain word is too dangerous to trust:
 *   - mode and warning tokens are bounded by non-letters on both sides, so "ANGLE" (Betaflight's
 *     arming-disabled flag name, shown while disarmed) never passes for ANGLE mode ("ANGL"), and
 *     "RESCUE FAIL"/"RESCUE N/A" warnings never pass for the rescue mode ("RESC").
 *   - Tokens that BF/INAV write with a trailing space ("HOR ", "AIR ", "RTH ") match with the
 *     space included; the left side must still not be a letter.
 *   - Home "locked" is the home symbol (0x11) IMMEDIATELY followed by a digit on the same row:
 *     Betaflight's osdPrintFloat writes the symbol, then digits with no padding; without a home
 *     fix the element is the symbol then a hyphen (0x2D).  An isolated 0x11 is the nav-map home
 *     marker and means nothing.  INAV's DJI-compatible Home Dist pads with spaces and prints a
 *     number even with no home, so INAV never reads as locked here.
 *   - Armed is tri-state; the mode text is drawn armed and disarmed alike and says nothing.
 *   - Transient screens (arm splash, post-disarm stats) replace the whole OSD.  They are flagged
 *     `overlay` and only `armed` is reported from them; cues.c holds every other fact on such a
 *     frame.  The INAV stats "DISARMED BY : FAILSAFE" must not reach the failsafe token list.
 *
 * The OSD is re-drawn often; the cue engine de-bounces anything that flickers (cues.c).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "facts.h"

#include <string.h>

/* Index into FACTS_MODES_MAX bits; the cue blip count follows the same order. */
const char *const facts_mode_name[FACTS_MODES_MAX] = { "ACRO", "ANGLE", "HORIZON", "TURTLE" };

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int is_letter(unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

static int match_at(const unsigned char *row, int cols, int i, const char *lit) {
    int k = 0;
    for (; lit[k]; k++) {
        if (i + k >= cols) return 0;
        if (lc(row[i + k]) != lc((unsigned char)lit[k])) return 0;
    }
    return k;
}

/* Literal substring anywhere (used for phrases whose own edges are already non-letters). */
static int has_lit(const osc_grid *g, const char *lit) {
    int n = (int)strlen(lit);
    if (n == 0) return 0;
    for (int r = 0; r < g->rows; r++) {
        const unsigned char *row = (const unsigned char *)g->cell[r];
        for (int i = 0; i + n <= g->cols; i++) {
            int k = 0;
            while (k < n && lc(row[i + k]) == lc((unsigned char)lit[k])) k++;
            if (k == n) return 1;
        }
    }
    return 0;
}

/* Whole word / phrase: the cell before is not a letter and the cell after the last non-space
 * character is not a letter. */
static int has_word(const osc_grid *g, const char *lit) {
    int n = (int)strlen(lit);
    if (n == 0) return 0;
    int trail = 0;
    while (n - trail > 0 && lit[n - trail - 1] == ' ') trail++;   /* "HOR ", "AIR ", "RTH " */
    for (int r = 0; r < g->rows; r++) {
        const unsigned char *row = (const unsigned char *)g->cell[r];
        for (int i = 0; i < g->cols; i++) {
            if (!match_at(row, g->cols, i, lit)) continue;
            if (i > 0 && is_letter(row[i - 1])) continue;
            int j = i + n;                                       /* first cell after the literal */
            if (trail == 0 && j < g->cols && is_letter(row[j])) continue;
            return 1;
        }
    }
    return 0;
}

/* ON ONE ROW: the home symbol immediately followed by ASCII digit(s).  See header. */
static int home_locked(const osc_grid *g) {
    for (int r = 0; r < g->rows; r++) {
        const unsigned char *row = (const unsigned char *)g->cell[r];
        for (int i = 0; i + 1 < g->cols; i++) {
            if (row[i] == 0x11 && row[i + 1] >= '0' && row[i + 1] <= '9') return 1;
        }
    }
    return 0;
}

int facts_read(const osc_grid *g, osc_facts *f) {
    if (!f) return 0;
    memset(f, 0, sizeof *f);
    f->armed = FACTS_ARMED_UNKNOWN;   /* zero would mean a known "disarmed" on an absent grid */
    if (!g || !g->present) return 0;
    int rows = g->rows, cols = g->cols;
    if (rows <= 0 || cols <= 0) return 0;
    if (rows > OSC_ROWS_MAX) rows = OSC_ROWS_MAX;
    if (cols > OSC_COLS_MAX) cols = OSC_COLS_MAX;
    osc_grid v = *g;                    /* clamped view; cell is fixed-size so the copy is safe */
    v.rows = rows;
    v.cols = cols;
    g = &v;

    /* ---- transient screens first: their only trustworthy fact is armed ---- */
    if (has_lit(g, "--- STATS ---") || has_lit(g, "*** STATS") || has_lit(g, "DISARMED BY")) {
        /* BF post-disarm stats (default on, up to 60 s) and INAV's 60 s stats screen.  INAV
         * lists the disarm reason, e.g. "DISARMED BY : FAILSAFE": overlay, armed = no. */
        f->overlay = 1;
        f->armed = FACTS_ARMED_NO;
        return 1;
    }
    if (has_lit(g, "! ARMED !") ||
        ((has_lit(g, "INAV VERSION:") || has_lit(g, "!NO HOME POSITION!")) && has_word(g, "ARMED"))) {
        /* INAV arm screen (~1.5 s, clears the grid): armed, nothing else read from it. */
        f->overlay = 1;
        f->armed = FACTS_ARMED_YES;
        return 1;
    }

    /* ---- flight modes (BF osdElementFlymode, INAV OSD_FLYMODE) ---- */
    if (has_word(g, "ACRO") || has_word(g, "AIR ")) f->mode_mask |= 1u << 0;   /* AIR = airmode */
    if (has_word(g, "ANGL")) f->mode_mask |= 1u << 1;                          /* never "ANGLE" */
    if (has_word(g, "HOR ")) f->mode_mask |= 1u << 2;
    if (has_word(g, "TURT")) f->mode_mask |= 1u << 3;                          /* INAV only */

    /* ---- rescue / RTH ---- */
    if (has_word(g, "RESC") || has_word(g, "N-RESC") || has_word(g, "RTH ") || has_word(g, "WRTH") ||
        has_word(g, "RTH"))
        f->rescue = 1;                  /* "RTH" word: "(RTH)", "STARTING RTH", "CANCEL WP TO EXIT RTH" */

    /* ---- failsafe / RC link ---- */
    if (has_word(g, "!FS!") || has_word(g, "FAILSAFE") || has_word(g, "FAIL SAFE")) f->failsafe = 1;
    if (has_word(g, "RXLOSS") || has_word(g, "BADRX") || has_word(g, "RC RX LINK LOST") ||
        has_word(g, "NO RC LINK"))
        f->link_lost = 1;

    f->home = (uint8_t)home_locked(g);

    /* ---- armed: tri-state; BF Flymode says nothing about it ---- */
    if (has_word(g, "ARMED")) f->armed = FACTS_ARMED_YES;
    else if (has_word(g, "DISARMED") || has_word(g, "READY") || has_word(g, "ARM IN") ||
             has_word(g, "CRASHFLIP SW"))
        f->armed = FACTS_ARMED_NO;
    else f->armed = FACTS_ARMED_UNKNOWN;

    /* BF post-arm splash: the grid holds only the centred "ARMED" (optionally ">CRASH FLIP<"
     * one row below) and none of the normal OSD facts; clears after ~0.5 s. */
    if (f->armed == FACTS_ARMED_YES && !f->mode_mask && !f->rescue && !f->failsafe && !f->link_lost &&
        !f->home) {
        f->overlay = 1;
        return 1;
    }

    return f->armed != FACTS_ARMED_UNKNOWN || f->mode_mask || f->rescue || f->failsafe || f->link_lost ||
           f->home;
}
