/*
 * preload.c — Audio Co-pilot's code inside dji_glasses: it reads the flight controller's OSD
 * character grid from the UI and plays the cue patterns through DJI's buzzer.
 *
 * OSD source: DuDisplayPortView_decodeBF / _decodeINAV fill the DisplayPort view's character
 * cells from the FC's OSD (Betaflight or INAV).  These wrappers call the real decode and then
 * copy the cells it just wrote into g_grid.  DuDisplayPortView__Done (the view is torn down)
 * clears it, so an ended OSD session is never read as facts going away.  The offsets into
 * DJI's Embedded Wizard objects are those of fw 01.00.1600 only (mod.json platforms).
 *
 * Playback: cues are emitted by cues.c from OSD facts only (discrete changes; no voltage or
 * other continuous value).  The player thread plays each pattern note by note through DJI's
 * BuzzerManager::playBack, the route mods/sounds uses; never on the UI's thread.
 *
 * Two threads: the worker evaluates the grid and offers cues to the queue; the player takes
 * one cue at a time and plays it.  An urgent cue (failsafe, link lost) replaces the playing
 * one; the player sees qq.seq changed between notes and stops the rest of the old pattern.
 * qq.seq is atomic: the worker bumps it under g_mu, the player reads it unlocked.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "tg.h"
#include "tg_status.h"
#include "cues.h"
#include "facts.h"
#include "osc.h"
#include "palette.h"

TG_MOD("audio_copilot");

/* Embedded Wizard DisplayPort view layout, verified on fw 01.00.1600 (libew_gls.so:
 * DuDisplayPortView_onDisplayPortRows, _setConfig, _decodeBF, _decodeINAV, DrawScreen). */
#define VIEW_MXDP      0xa8u   /* view -> MxDisplayPort (NULL: no OSD on screen) */
#define VIEW_CELLS     0x150u  /* view -> MxContainerDynamicArray of the character cells */
#define MXDP_ROWS      0xc8u   /* MxDisplayPort -> uint32 rows (16 BF, 20 INAV) */
#define MXDP_COLS      0xccu   /* MxDisplayPort -> uint32 columns (30 BF, 53 INAV) */
#define CELL_CODE      0x20u   /* cell object (UInt16) -> uint16 character code */
#define BF_ROWS        16
#define BF_COLS        30
#define INAV_ROWS      20
#define INAV_COLS      53

typedef void *(*get_instance_fn)(void);
typedef int (*play_back_fn)(void *, int, int, int);
typedef void *(*array_at_fn)(void *, int);

static const tg_host *H;
static int g_active;
static int g_inited;
static get_instance_fn g_instance;
static play_back_fn g_play_back;
static array_at_fn g_at;             /* the bounds-checked MxContainerDynamicArray_At */
static void (*g_decode_bf)(void *);  /* the real DuDisplayPortView_decodeBF / _decodeINAV */
static void (*g_decode_inav)(void *);
static int g_miss_bf, g_miss_inav;   /* a missing real symbol is logged once */

/* g_mu guards the settings, the cue state and the queue.  The UI thread never takes it. */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv;
static pthread_t g_worker;           /* evaluates the grid, offers cues */
static pthread_t g_player;           /* plays one cue at a time */

/* the shared grid: written by the OSD hook (UI thread) under a try-lock, read by the worker */
static pthread_mutex_t g_grid_mu = PTHREAD_MUTEX_INITIALIZER;
static osc_grid g_grid;
static uint32_t g_gen;

/* settings, re-read on change */
static cue_settings g_set;
static int g_enabled;                /* g_set.enabled, for status_write without g_mu */
static int g_playing;                /* a pattern is sounding, for status_write without g_mu */
static cue_state g_state;
static cue_queue g_qq;
static uint32_t g_played_seq;        /* the player's last seen qq.seq */
static char g_status_path[256];
static pthread_mutex_t g_st_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_last[32];              /* the last cue played, for the status "value" */
static char g_shown[512];            /* the last status text written */

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void read_settings(cue_settings *s) {
    char v[32];
    memset(s, 0, sizeof *s);
    s->enabled = H->cfg_get(NULL, "enabled", v, sizeof v) <= 0 || v[0] != '0';
    s->mode_mask = 0;
    if (H->cfg_get(NULL, "mode_acrobatic", v, sizeof v) > 0 && v[0] == '1') s->mode_mask |= 1 << 0;
    if (H->cfg_get(NULL, "mode_angle", v, sizeof v) > 0 && v[0] == '1') s->mode_mask |= 1 << 1;
    if (H->cfg_get(NULL, "mode_horizon", v, sizeof v) > 0 && v[0] == '1') s->mode_mask |= 1 << 2;
    if (H->cfg_get(NULL, "mode_turtle", v, sizeof v) > 0 && v[0] == '1') s->mode_mask |= 1 << 3;
    s->armed_cues = H->cfg_get(NULL, "armed_cues", v, sizeof v) <= 0 || v[0] != '0';
    s->home_lock = H->cfg_get(NULL, "home_lock", v, sizeof v) <= 0 || v[0] != '0';
    s->home_duplicate_s = H->cfg_get(NULL, "home_duplicate_s", v, sizeof v) > 0 ? atoi(v) : 30;
    s->quiet_s = H->cfg_get(NULL, "quiet_s", v, sizeof v) > 0 ? atoi(v) : 2;
    if (H->cfg_get(NULL, "queue_policy", v, sizeof v) > 0) {
        if (!strcmp(v, "Replace")) s->queue_policy = CUE_Q_REPLACE;
        else if (!strcmp(v, "Queue")) s->queue_policy = CUE_Q_APPEND;
        else s->queue_policy = CUE_Q_DROP;
    } else s->queue_policy = CUE_Q_DROP;
    s->verify_polls = H->cfg_get(NULL, "verify_polls", v, sizeof v) > 0 ? atoi(v) : 2;
    if (s->verify_polls < 1) s->verify_polls = 1;
}

static int read_volume(void) {
    char v[16];
    int x = H->cfg_get(NULL, "volume", v, sizeof v) > 0 ? atoi(v) : 9;
    return x < 2 ? 2 : x > 18 ? 18 : x;
}

/* The status file (tg_status.h): shown on Home and the mod's page.  Written only when the
 * text changes (the run dir is on flash), outside g_mu.  last: a new cue name, or NULL to
 * keep the one shown. */
static void status_write(const char *last) {
    char text[512], value[64];
    pthread_mutex_lock(&g_st_mu);
    if (last) snprintf(g_last, sizeof g_last, "%s", last);
    if (*g_status_path) {
        char shortv[24];
        if (g_last[0]) snprintf(value, sizeof value, "Last: %s", g_last);
        else snprintf(value, sizeof value, "Listening");
        snprintf(shortv, sizeof shortv, "%s", value);   /* the rail's LIVE footer (mod.json home.footer) */
        int n = tg_status_self(text, sizeof text);
        if (n >= 0 && (size_t)n < sizeof text) {
            snprintf(text + n, sizeof text - n, "tone=%s\nvalue=%s\ndetail=cues %s, %s\nshort=%s\n",
                     g_last[0] ? "blue" : "grey", value,
                     __atomic_load_n(&g_enabled, __ATOMIC_RELAXED) ? "on" : "off",
                     __atomic_load_n(&g_playing, __ATOMIC_RELAXED) ? "sounding" : "idle", shortv);
            if (strcmp(text, g_shown) != 0 && tg_status_store(g_status_path, text) == 0)
                snprintf(g_shown, sizeof g_shown, "%s", text);
        }
    }
    pthread_mutex_unlock(&g_st_mu);
}

/* The OSD hook (UI thread) hands the grid over here.  It never waits: a frame that finds the
 * copy busy is dropped, and the next decode comes within a frame or two.  NULL (no OSD on
 * screen, or the session ended) marks the grid absent. */
static void ac_osd_update(const osc_grid *g) {
    if (pthread_mutex_trylock(&g_grid_mu) != 0) return;
    if (!g || !g->present) {
        g_grid.present = 0;
    } else {
        int rows = g->rows < 1 ? 1 : g->rows > OSC_ROWS_MAX ? OSC_ROWS_MAX : g->rows;
        int cols = g->cols < 1 ? 1 : g->cols > OSC_COLS_MAX ? OSC_COLS_MAX : g->cols;
        g_grid.rows = rows;
        g_grid.cols = cols;
        memcpy(g_grid.cell, g->cell, sizeof g_grid.cell);
        g_grid.present = 1;
    }
    g_grid.gen = __atomic_add_fetch(&g_gen, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_grid_mu);
}

/* Copy the cells the real decode just wrote.  Runs on the UI thread right after the decode. */
static void capture(void *view, int def_rows, int def_cols) {
    if (!view || !g_at) {
        ac_osd_update(NULL);
        return;
    }
    char *mxdp;
    memcpy(&mxdp, (char *)view + VIEW_MXDP, sizeof mxdp);
    if (!mxdp) {   /* the OSD is hidden: onDisplayPortRows only traces and returns */
        ac_osd_update(NULL);
        return;
    }
    uint32_t rows = 0, cols = 0;
    memcpy(&rows, mxdp + MXDP_ROWS, sizeof rows);
    memcpy(&cols, mxdp + MXDP_COLS, sizeof cols);
    if (rows < 1 || rows > OSC_ROWS_MAX) rows = (uint32_t)def_rows;
    if (cols < 1 || cols > OSC_COLS_MAX) cols = (uint32_t)def_cols;

    osc_grid g;
    memset(&g, 0, sizeof g);
    g.rows = (int)rows;
    g.cols = (int)cols;
    g.present = 1;
    char *cells = (char *)view + VIEW_CELLS;
    for (int r = 0; r < g.rows; r++) {
        for (int c = 0; c < g.cols; c++) {
            void *item = g_at(cells, r * g.cols + c);
            char ch = ' ';
            if (item) {
                uint16_t code;
                memcpy(&code, (char *)item + CELL_CODE, sizeof code);
                if (code >= 0x21 && code <= 0x7e) ch = (char)code;     /* printable ASCII */
                else if (code > 0 && code < 0x100) ch = (char)code;    /* FC symbols: 0x11 = home */
            }
            g.cell[r][c] = ch;
        }
    }
    ac_osd_update(&g);
}

/* Interposers: the UI calls these through libew_gls.so's PLT.  Children that inherit
 * LD_PRELOAD lack the library (and never run tg_mod_init, so H is NULL there), so the real
 * function is resolved lazily and a miss is a plain return.  decodeBF/_decodeINAV are
 * pre-resolved in tg_mod_init, so the first decode does not call dlsym on the UI thread;
 * __Done stays lazy: mods/osd_fonts wraps it too and the chain audio_copilot -> osd_fonts ->
 * libew_gls depends on the preload order (host/core/src/plan.ts puts the mods in id order,
 * audio_copilot before osd_fonts), which RTLD_NEXT follows. */
__attribute__((visibility("default"))) void DuDisplayPortView_decodeBF(void *view) {
    void (*fn)(void *) = __atomic_load_n(&g_decode_bf, __ATOMIC_ACQUIRE);
    if (!fn) {
        fn = (void (*)(void *))dlsym(RTLD_NEXT, "DuDisplayPortView_decodeBF");
        if (fn) __atomic_store_n(&g_decode_bf, fn, __ATOMIC_RELEASE);
        else if (H && !__atomic_exchange_n(&g_miss_bf, 1, __ATOMIC_RELAXED))
            TG_LOG(H, TG_WARN, "DuDisplayPortView_decodeBF not found; the OSD is not read");
    }
    if (!fn) return;
    fn(view);
    if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) capture(view, BF_ROWS, BF_COLS);
}

__attribute__((visibility("default"))) void DuDisplayPortView_decodeINAV(void *view) {
    void (*fn)(void *) = __atomic_load_n(&g_decode_inav, __ATOMIC_ACQUIRE);
    if (!fn) {
        fn = (void (*)(void *))dlsym(RTLD_NEXT, "DuDisplayPortView_decodeINAV");
        if (fn) __atomic_store_n(&g_decode_inav, fn, __ATOMIC_RELEASE);
        else if (H && !__atomic_exchange_n(&g_miss_inav, 1, __ATOMIC_RELAXED))
            TG_LOG(H, TG_WARN, "DuDisplayPortView_decodeINAV not found; the OSD is not read");
    }
    if (!fn) return;
    fn(view);
    if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) capture(view, INAV_ROWS, INAV_COLS);
}

__attribute__((visibility("default"))) void DuDisplayPortView__Done(void *view) {
    static void (*real)(void *);
    void (*fn)(void *) = __atomic_load_n(&real, __ATOMIC_RELAXED);
    if (!fn) {
        fn = (void (*)(void *))dlsym(RTLD_NEXT, "DuDisplayPortView__Done");
        __atomic_store_n(&real, fn, __ATOMIC_RELAXED);
    }
    if (fn) fn(view);
    /* the view and its cell array are gone now: no OSD session until the next decode */
    if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) ac_osd_update(NULL);
}

/* Duty for a designed note duty at the configured cue duty (volume): a piezo's fundamental
 * follows sin(pi * duty), loudest at 50 %, so scale through it.  9 (the default) is the
 * designed duty as it is; the output stays within 1..18 % (stock clicks are 8 %). */
static int cue_duty(unsigned designed, int vol) {
    if (!designed) return 0;
    double a = sin(M_PI * (double)designed / 100.0) * (double)vol / 9.0;
    if (a >= 1.0) return 18;
    int d = (int)lround(asin(a) / M_PI * 100.0);
    if (d < 1) d = 1;
    if (d > 18) d = 18;
    return d;
}

/* Play one pattern on the player thread.  DJI's playBack blocks for each note; between notes
 * look at qq.seq so an interruption stops the rest of this pattern.  Returns 1 if it finished,
 * 0 if interrupted. */
static int play(const cue_event *e, uint32_t seq) {
    const cue_pattern *p = cue_event_pattern(e);
    if (!p || !g_instance || !g_play_back) return 1;
    int vol = read_volume();   /* a config read, once per pattern */
    void *mgr = g_instance();
    if (!mgr) return 1;
    for (int i = 0; i < p->count; i++) {
        if (__atomic_load_n(&g_qq.seq, __ATOMIC_ACQUIRE) != seq) return 0;
        const cue_note *n = &p->n[i];
        int d = cue_duty(n->duty, vol);
        if (d) g_play_back(mgr, n->hz, d, n->ms);
        else usleep((useconds_t)n->ms * 1000);
    }
    return 1;
}

static void *player(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (!__atomic_load_n(&g_active, __ATOMIC_ACQUIRE) || __atomic_load_n(&g_qq.seq, __ATOMIC_ACQUIRE) == g_played_seq)
            pthread_cond_wait(&g_cv, &g_mu);
        uint32_t seq = __atomic_load_n(&g_qq.seq, __ATOMIC_ACQUIRE);
        g_played_seq = seq;
        cue_event e = g_qq.ev;
        __atomic_store_n(&g_playing, 1, __ATOMIC_RELAXED);
        cue_mark_played(&g_state, &e, now_ms());
        pthread_mutex_unlock(&g_mu);

        status_write(cue_kind_name(e.kind));
        play(&e, seq);

        int idle = 0;
        pthread_mutex_lock(&g_mu);
        if (__atomic_load_n(&g_qq.seq, __ATOMIC_ACQUIRE) == seq) {   /* not interrupted by an urgent cue */
            cue_queue_finish(&g_qq, now_ms());
            if (cue_queue_next(&g_qq, now_ms())) {
                pthread_cond_signal(&g_cv);
            } else if (__atomic_load_n(&g_qq.seq, __ATOMIC_ACQUIRE) == g_played_seq) {
                __atomic_store_n(&g_playing, 0, __ATOMIC_RELAXED);
                idle = 1;
            }
        }
        pthread_mutex_unlock(&g_mu);
        if (idle) status_write(NULL);
    }
    return NULL;
}

static void *worker(void *arg) {
    (void)arg;
    for (;;) {
        usleep(100 * 1000);   /* 10 Hz: plenty for OSD-rate changes */
        if (!__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) continue;
        osc_grid snap;
        pthread_mutex_lock(&g_grid_mu);
        snap = g_grid;
        pthread_mutex_unlock(&g_grid_mu);

        uint32_t t = now_ms();
        cue_event ev[8];
        pthread_mutex_lock(&g_mu);
        cue_settings s = g_set;
        if (!s.enabled) {
            /* Paused: drop the history and pending cues, so switching back on seeds from the
             * OSD as it is then instead of cueing what changed while it was off. */
            cue_reset(&g_state, &s);
            g_qq.qn = 0;
            pthread_mutex_unlock(&g_mu);
            continue;
        }
        int n = cue_evaluate(&g_state, &s, &snap, t, ev, 8);
        for (int i = 0; i < n; i++)
            if (cue_queue_offer(&g_qq, &s, &ev[i], t)) pthread_cond_signal(&g_cv);
        pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}

__attribute__((visibility("default"))) void tg_mod_changed(int what) {
    if (!(what & TG_CHANGED_CONFIG)) return;
    if (!__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) return;
    cue_settings s;
    read_settings(&s);
    pthread_mutex_lock(&g_mu);
    g_set = s;
    pthread_mutex_unlock(&g_mu);
    __atomic_store_n(&g_enabled, s.enabled, __ATOMIC_RELAXED);
    status_write(NULL);
    TG_LOG(H, TG_INFO, "settings changed: enabled=%d modes=%x quiet=%ds policy=%d", s.enabled, s.mode_mask,
           s.quiet_s, s.queue_policy);
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    if (__atomic_exchange_n(&g_inited, 1, __ATOMIC_ACQ_REL)) return 0;   /* one init per process */
    H = host;
    /* best effort, before any UI thread can reach the hooks; the hooks retry lazily */
    void (*bf)(void *) = (void (*)(void *))dlsym(RTLD_NEXT, "DuDisplayPortView_decodeBF");
    void (*inav)(void *) = (void (*)(void *))dlsym(RTLD_NEXT, "DuDisplayPortView_decodeINAV");
    if (bf) __atomic_store_n(&g_decode_bf, bf, __ATOMIC_RELEASE);
    if (inav) __atomic_store_n(&g_decode_inav, inav, __ATOMIC_RELEASE);
    char run[200];
    if (H->path(TG_PATH_KIND_RUN, NULL, run, sizeof run) > 0)
        snprintf(g_status_path, sizeof g_status_path, "%s/status", run);

    g_instance = (get_instance_fn)dlsym(RTLD_DEFAULT, "_ZN13BuzzerManager11getInstanceEv");
    g_play_back = (play_back_fn)dlsym(RTLD_DEFAULT, "_ZN13BuzzerManager8playBackEiii");
    if (!g_instance || !g_play_back)
        TG_LOG(H, TG_WARN, "DJI's buzzer API not found; cues will be silent");
    g_at = (array_at_fn)dlsym(RTLD_DEFAULT, "MxContainerDynamicArray_At");
    if (!g_at) TG_LOG(H, TG_WARN, "OSD cell accessor not found; no OSD is read");

    read_settings(&g_set);
    __atomic_store_n(&g_enabled, g_set.enabled, __ATOMIC_RELAXED);
    cue_reset(&g_state, &g_set);
    memset(&g_qq, 0, sizeof g_qq);
    g_played_seq = 0;

    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&g_cv, &ca);
    pthread_condattr_destroy(&ca);

    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&g_player, &a, player, NULL);
    if (r == 0) r = pthread_create(&g_worker, &a, worker, NULL);
    pthread_attr_destroy(&a);
    if (r != 0) {
        TG_LOG(H, TG_ERROR, "no cue thread; audio co-pilot inactive");
        return -1;   /* g_active stays 0: the hooks pass straight through */
    }
    pthread_mutex_lock(&g_mu);
    __atomic_store_n(&g_active, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_mu);
    status_write("");
    TG_LOG(H, TG_INFO, "ready: enabled=%d modes=%x policy=%d", g_set.enabled, g_set.mode_mask, g_set.queue_policy);
    return 0;
}
