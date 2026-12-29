/*
 * osc.h — the OSD text snapshot the cue engine reads (pure data, host-testable).
 *
 * The preload fills an osc_grid from whatever OSD characters the UI receives
 * (see preload.c); the engine treats it as a fixed-size character canvas:
 * padded with spaces, NUL-terminated, and stamped with a generation that
 * changes whenever the grid changes, so a test or a replay can feed it
 * directly.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef AUDIO_COPILOT_OSC_H
#define AUDIO_COPILOT_OSC_H

#include <stdint.h>

/* The goggles' canvases: 30x16 default, 53x20 HD (docs, mods/osd_fonts). The engine works on
 * whatever rows/cols the grid says it has, up to these maxima. */
#define OSC_ROWS_MAX 20
#define OSC_COLS_MAX 53

typedef struct {
    int rows, cols;
    char cell[OSC_ROWS_MAX][OSC_COLS_MAX];   /* a space where the UI has no character */
    uint32_t gen;                            /* bumped on every change */
    int present;                             /* 0: no OSD session (nothing a cue may trust) */
} osc_grid;

/* Case-insensitive substring search of row `r`; -1 if none. */
int osc_find(const osc_grid *g, int r, const char *needle);
/* Does any row contain `needle` (case-insensitive)? */
int osc_any(const osc_grid *g, const char *needle);
/* Copy row `r` into out (at most n bytes, trimmed at the right). */
void osc_row(const osc_grid *g, int r, char *out, int n);
/* Copy the whole canvas into out as rows separated by '\n' (for tests/logs). */
void osc_text(const osc_grid *g, char *out, int n);

#endif
