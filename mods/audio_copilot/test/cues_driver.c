/* Host driver for the Audio Co-pilot cue engine.  stdin, tab-separated commands:
 *   facts <rows> <cols> <row>:<text> ...   build a grid and print the facts it yields
 *   eval <rows> <cols> <now_ms> <row>:<text> ...   one snapshot through the engine; prints cues
 *   absent <now_ms>                                an absent grid through the engine
 *   factsabs                                       facts_read on an absent grid
 *   mode <mask> <quiet_s> <verify_polls> <policy> <home_lock> [armed_cues] [home_duplicate_s]
 *   seed                                           reset the engine state
 *   palette | patterns                             the earcon table
 *   queue <kind> <mode> <urgent> <ms>              offer a cue and print what the queue does
 *   qnext <ms> | qfinish <ms> | qreset
 *   plen <kind> [mode]                             estimated duration of that cue's pattern
 *   names                                          every kind and mode name, and the out-of-range ends
 *   sweep <kind> <mode> <n>                        n offers back to back, prints the pending count
 * Text fields take \xNN escapes (0x11 = the FC's home symbol, 0x2d = its dash).
 * Every answer ends with "--".  SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../cues.h"
#include "../facts.h"
#include "../osc.h"
#include "../palette.h"

/* The mod.json defaults (quiet 2 s, polls 2, Skip, home 30 s).  The tests always send a mode line
 * before using the engine, so these only matter for a driver session that never sets them. */
static cue_settings S = { .enabled = 1, .mode_mask = 0xf, .home_lock = 1, .home_duplicate_s = 30,
                          .quiet_s = 2, .queue_policy = CUE_Q_DROP, .armed_cues = 1, .failsafe_linger_s = 2,
                          .verify_polls = 2 };
static cue_state ST;
static cue_queue Q;
static uint32_t GEN;

static int hex1(const char *p) {
    if (p[0] >= '0' && p[0] <= '9') return p[0] - '0';
    if (p[0] >= 'a' && p[0] <= 'f') return p[0] - 'a' + 10;
    if (p[0] >= 'A' && p[0] <= 'F') return p[0] - 'A' + 10;
    return -1;
}

static void set_row(osc_grid *g, const char *spec) {
    const char *c = strchr(spec, ':');
    if (!c) return;
    int r = atoi(spec);
    if (r < 0 || r >= g->rows) return;
    for (int i = 0; i < g->cols; i++) g->cell[r][i] = ' ';
    int x = 0;
    for (const char *p = c + 1; *p && x < g->cols; p++) {
        if (p[0] == '\\' && p[1] == 'x' && hex1(p + 2) >= 0 && hex1(p + 3) >= 0) {
            g->cell[r][x++] = (char)(hex1(p + 2) * 16 + hex1(p + 3));
            p += 3;
        } else {
            g->cell[r][x++] = *p;
        }
    }
}

static void print_cue(const cue_event *e) {
    printf("%s", cue_kind_name(e->kind));
    if (e->kind == CUE_MODE_ENTER || e->kind == CUE_MODE_EXIT) printf(":%s", cue_mode_name(e->mode));
}

static void build(osc_grid *g, int rows, int cols) {
    memset(g, 0, sizeof *g);
    g->rows = rows <= OSC_ROWS_MAX ? rows : OSC_ROWS_MAX;
    g->cols = cols <= OSC_COLS_MAX ? cols : OSC_COLS_MAX;
    g->present = 1;
    for (int r = 0; r < g->rows; r++) memset(g->cell[r], ' ', (size_t)g->cols);
}

int main(void) {
    char line[2048];
    osc_grid g;
    memset(&g, 0, sizeof g);
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        char *f[40] = { 0 };
        int nf = 0;
        char *p = line;
        while (p && nf < 40) { f[nf++] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
        for (int i = nf; i < 40; i++) f[i] = "";   /* missing fields read as empty, never NULL */

        if (!strcmp(f[0], "facts")) {
            int rows = atoi(f[1]), cols = atoi(f[2]);
            build(&g, rows, cols);
            for (int i = 3; i < nf; i++) set_row(&g, f[i]);
            osc_facts x;
            int any = facts_read(&g, &x);
            printf("any=%d armed=%d modes=%x rescue=%d failsafe=%d link=%d home=%d overlay=%d\n", any, x.armed,
                   x.mode_mask, x.rescue, x.failsafe, x.link_lost, x.home, x.overlay);
        } else if (!strcmp(f[0], "eval")) {
            int rows = atoi(f[1]), cols = atoi(f[2]);
            uint32_t now = (uint32_t)strtoul(f[3], NULL, 10);
            build(&g, rows, cols);
            for (int i = 4; i < nf; i++) set_row(&g, f[i]);
            g.gen = ++GEN;
            cue_event ev[8];
            int n = cue_evaluate(&ST, &S, &g, now, ev, 8);
            for (int i = 0; i < n; i++) {
                printf("%s", cue_kind_name(ev[i].kind));
                if (ev[i].kind == CUE_MODE_ENTER || ev[i].kind == CUE_MODE_EXIT)
                    printf(" %s", cue_mode_name(ev[i].mode));
                if (ev[i].urgent) printf(" !");
                printf("\n");
                cue_mark_played(&ST, &ev[i], now);
            }
        } else if (!strcmp(f[0], "factsabs")) {
            /* facts_read on an absent grid: armed must stay UNKNOWN, not "disarmed" */
            memset(&g, 0, sizeof g);
            g.present = 0;
            osc_facts x;
            int any = facts_read(&g, &x);
            printf("any=%d armed=%d modes=%x rescue=%d failsafe=%d link=%d home=%d overlay=%d\n", any, x.armed,
                   x.mode_mask, x.rescue, x.failsafe, x.link_lost, x.home, x.overlay);
        } else if (!strcmp(f[0], "absent")) {
            uint32_t now = (uint32_t)strtoul(f[1], NULL, 10);
            memset(&g, 0, sizeof g);
            g.gen = ++GEN;
            g.present = 0;
            cue_event ev[8];
            int n = cue_evaluate(&ST, &S, &g, now, ev, 8);
            for (int i = 0; i < n; i++) printf("%s\n", cue_kind_name(ev[i].kind));
        } else if (!strcmp(f[0], "mode")) {
            S.mode_mask = (int)strtol(f[1], NULL, 16);
            S.quiet_s = atoi(f[2]);
            S.verify_polls = atoi(f[3]);
            S.queue_policy = atoi(f[4]);
            S.home_lock = atoi(f[5]);
            if (nf > 6) S.armed_cues = atoi(f[6]);
            if (nf > 7) S.home_duplicate_s = atoi(f[7]);
        } else if (!strcmp(f[0], "seed")) {
            cue_reset(&ST, &S);
            GEN = 0;
        } else if (!strcmp(f[0], "palette")) {
            for (int k = 0; k < CUE_KINDS; k++) {
                const cue_pattern *pt = cue_palette(k);
                printf("%s:", cue_kind_name(k));
                for (int i = 0; i < pt->count; i++) printf(" %u/%u/%u", pt->n[i].hz, pt->n[i].duty, pt->n[i].ms);
                printf("\n");
            }
        } else if (!strcmp(f[0], "queue")) {
            cue_event e = { .kind = atoi(f[1]), .mode = atoi(f[2]), .urgent = atoi(f[3]) };
            uint32_t now = (uint32_t)strtoul(f[4], NULL, 10);
            int started = cue_queue_offer(&Q, &S, &e, now);
            printf("offer=%d playing=", started);
            if (Q.playing) print_cue(&Q.ev); else printf("-");
            printf(" pending=%d", Q.qn);
            for (int i = 0; i < Q.qn; i++) { printf(" "); print_cue(&Q.q[i]); }
            printf("\n");
        } else if (!strcmp(f[0], "qnext")) {
            int r = cue_queue_next(&Q, (uint32_t)strtoul(f[1], NULL, 10));
            printf("next=%d playing=", r);
            if (Q.playing) print_cue(&Q.ev); else printf("-");
            printf(" pending=%d\n", Q.qn);
        } else if (!strcmp(f[0], "qfinish")) {
            cue_queue_finish(&Q, (uint32_t)strtoul(f[1], NULL, 10));
            printf("playing=");
            if (Q.playing) print_cue(&Q.ev); else printf("-");
            printf(" pending=%d\n", Q.qn);
        } else if (!strcmp(f[0], "qreset")) {
            memset(&Q, 0, sizeof Q);
            printf("ok\n");
        } else if (!strcmp(f[0], "qprios")) {
            /* the pending list as "pending=N|name|name|...", for order and bound checks */
            printf("pending=%d", Q.qn);
            for (int i = 0; i < Q.qn; i++) { printf("|"); print_cue(&Q.q[i]); }
            printf("\n");
        } else if (!strcmp(f[0], "patterns")) {
            /* the full palette plus each event's pattern: "kind[:mode] hz/duty/ms ..." */
            for (int k = 0; k < CUE_KINDS; k++) {
                const cue_pattern *pt = cue_palette(k);
                printf("%s", cue_kind_name(k));
                for (int i = 0; i < pt->count; i++) printf(" %u/%u/%u", pt->n[i].hz, pt->n[i].duty, pt->n[i].ms);
                printf("\n");
            }
            for (int m = 0; m < CUE_MODES_MAX; m++) {
                for (int k = CUE_MODE_ENTER; k <= CUE_MODE_EXIT; k++) {
                    cue_event e = { .kind = k, .mode = m };
                    const cue_pattern *pt = cue_event_pattern(&e);
                    printf("%s:%s", cue_kind_name(k), cue_mode_name(m));
                    for (int i = 0; i < pt->count; i++) printf(" %u/%u/%u", pt->n[i].hz, pt->n[i].duty, pt->n[i].ms);
                    printf("\n");
                }
            }
        } else if (!strcmp(f[0], "plen")) {
            /* estimated duration of a cue's pattern: plen <kind> [mode] */
            cue_event e = { .kind = atoi(f[1]), .mode = nf > 2 ? atoi(f[2]) : 0 };
            printf("%u\n", cue_pattern_ms(cue_event_pattern(&e)));
        } else if (!strcmp(f[0], "names")) {
            for (int k = -1; k <= CUE_KINDS; k++) {
                const char *s = cue_kind_name(k);
                printf("kind %d %s\n", k, s ? s : "(null)");
            }
            for (int m = -1; m <= FACTS_MODES_MAX; m++) {
                const char *s = cue_mode_name(m);
                printf("mode %d %s\n", m, s ? s : "(null)");
            }
        } else if (!strcmp(f[0], "sweep")) {
            /* sweep <kind> <mode> <n>: offer the same cue n times back to back (overflow check) */
            int kind = atoi(f[1]), mode = atoi(f[2]), n = atoi(f[3]);
            memset(&Q, 0, sizeof Q);
            for (int i = 0; i < n; i++) {
                cue_event e = { .kind = kind, .mode = mode, .urgent = 0 };
                cue_queue_offer(&Q, &S, &e, (uint32_t)(i * 10));
            }
            printf("pending=%d\n", Q.qn);
        }
        printf("--\n");
        fflush(stdout);
    }
    return 0;
}
