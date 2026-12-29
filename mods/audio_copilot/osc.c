/*
 * osc.c — reading the OSD character snapshot (osc.h).  Tiny, pure, host-testable.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "osc.h"

#include <string.h>

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

/* First occurrence of needle in the first len bytes of hay, case-insensitively. */
static int find_ci(const char *hay, int len, const char *needle) {
    int n = (int)strlen(needle);
    if (n == 0) return 0;
    for (int i = 0; i + n <= len; i++) {
        int k = 0;
        while (k < n && lower((unsigned char)hay[i + k]) == lower((unsigned char)needle[k])) k++;
        if (k == n) return i;
    }
    return -1;
}

int osc_find(const osc_grid *g, int r, const char *needle) {
    if (!g || r < 0 || r >= g->rows) return -1;
    return find_ci(g->cell[r], g->cols, needle);
}

int osc_any(const osc_grid *g, const char *needle) {
    if (!g) return 0;
    for (int r = 0; r < g->rows; r++)
        if (osc_find(g, r, needle) >= 0) return 1;
    return 0;
}

void osc_row(const osc_grid *g, int r, char *out, int n) {
    if (!out || n <= 0) return;
    out[0] = 0;
    if (!g || r < 0 || r >= g->rows) return;
    int len = g->cols < n - 1 ? g->cols : n - 1;
    int end = len;
    while (end > 0 && g->cell[r][end - 1] == ' ') end--;
    memcpy(out, g->cell[r], (size_t)end);
    out[end] = 0;
}

void osc_text(const osc_grid *g, char *out, int n) {
    if (!out || n <= 0) return;
    out[0] = 0;
    if (!g) return;
    int used = 0;
    for (int r = 0; r < g->rows && used < n - 1; r++) {
        int len = g->cols;
        while (len > 0 && g->cell[r][len - 1] == ' ') len--;
        if (len > n - 1 - used) len = n - 1 - used;
        memcpy(out + used, g->cell[r], (size_t)len);
        used += len;
        if (r + 1 < g->rows && used < n - 1) out[used++] = '\n';
    }
    out[used] = 0;
}
