/*
 * analog_bridge — the Analog FPV control screen on the goggles' menu.
 *
 * One menu row ("Analog FPV") opens this app. It shows what the OpenDJI
 * Sparrow2 stack is doing and drives it:
 *
 *   Band / Channel  pick an FPV band and channel
 *   Tune            start the daemon if needed and tune to that frequency
 *   Scan            one full-band RSSI sweep, then tune to the strongest
 *   Receive         start or stop s2_sdr_daemon (Stop restores stock O4)
 *   Status          slot, hook (PING on iface 10), signal, sync confidence
 *
 * The heavy lifting is done by the already-built OpenDJI binaries staged in
 * /data/local/tmp (s2_usb3_ctl, s2_sdr_daemon, s2_ap_hook.bin, die_probe).
 * This app shells to them and speaks the daemon's own file protocol
 * (odji/analog.cmd, odji/analog.status, odji/sdr-canvas.bin). The separate
 * preload analog.so puts the decoded picture on the panel.
 *
 * The hook is NOT loaded from here: OpenDJI's s2_ap_bringup.py is a HOST
 * script that drives `adb` and the Sparrow2 LK UART console from a PC. Run it
 * once per power-cycle; this screen then works. That bringup is deliberately
 * not re-implemented inside dji_glasses.
 *
 * Safety: never writes /system, never flashes, never touches cmpu_pro, never
 * switches the pigeon slot (a stock-UI action). Receive-only: the hook
 * hard-blocks TXDFE and the CP/TX-release registers.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tg_ui.h"
#include "tgc.h"

#define ODJI      "/data/local/tmp/odji"
#define USB3CTL   "/data/local/tmp/s2_usb3_ctl"
#define DAEMON    "/data/local/tmp/s2_sdr_daemon"
#define SLOTFILE  "/cali/sdr/nvram/pigeon_current_type"
#define CANVAS    ODJI "/sdr-canvas.bin"
#define CMDLINE   ODJI "/analog.cmd"
#define STATUS    ODJI "/analog.status"
#define SCANTXT   ODJI "/scan-results.txt"

/* FPV bands, in the daemon's own numbering (BAND_NAMES / BAND_FREQ in
 * s2_sdr_daemon.c). Names and frequencies must stay in step with it. */
#define NBANDS 7
static const char *const BAND_NAME[NBANDS] = { "R", "A", "B", "E", "F", "H", "L" };
static const char *const BAND_DETAIL[NBANDS] = {
    "Raceband · 5658-5917", "Boscam A · 5865-5725", "Boscam B · 5733-5866",
    "Boscam E · 5705-5945", "Fatshark · 5740-5880", "Band H · 5653-6003",
    "Lowband · 5333-5613",
};
static const int BAND_FREQ[NBANDS][8] = {
    { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 }, /* R */
    { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 }, /* A */
    { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 }, /* B */
    { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 }, /* E */
    { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 }, /* F */
    { 5653, 5703, 5753, 5803, 5853, 5903, 5953, 6003 }, /* H */
    { 5333, 5373, 5413, 5453, 5493, 5533, 5573, 5613 }, /* L */
};

/* ---- helpers ------------------------------------------------------------- */

static const char *real_path(char *buf, size_t n, const char *abs) {
    return tgc_path(buf, n, abs);
}

static long read_line(const char *path, char *buf, size_t n) {
    char p[TGC_PATH_MAX];
    long r = tgc_read(real_path(p, sizeof p, path), buf, n);
    buf[n - 1] = 0;
    if (r < 0) { buf[0] = 0; return -1; }
    buf[strcspn(buf, "\r\n")] = 0;
    return r;
}

/* The value of "key=value" in the daemon's status text, or "" . */
static const char *status_get(const char *text, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    out[0] = 0;
    for (const char *p = text; p && *p; ) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t len = strcspn(v, "\n");
            if (len >= n) len = n - 1;
            memcpy(out, v, len);
            out[len] = 0;
            return out;
        }
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        p = nl + 1;
    }
    return out;
}

/* Run a command through the shell, quietly, and wait for it. */
static int run(const char *fmt, ...) {
    char cmd[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    int rc = system(cmd);
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}

static int daemon_running(void) {
    return run("pgrep -f '%s --daemon' >/dev/null 2>&1", DAEMON) == 0;
}

/* Wait until no daemon process is left (it holds iface 10 until it exits). */
static int daemon_gone(int ms) {
    for (int t = 0; t < ms; t += 100) {
        if (!daemon_running()) return 1;
        tgc_sleep_ms(100);
    }
    return !daemon_running();
}

static void send_cmd(const char *line) {
    char p[TGC_PATH_MAX], dir[TGC_PATH_MAX];
    tgc_mkdirs(real_path(dir, sizeof dir, ODJI), 0777);
    FILE *f = fopen(real_path(p, sizeof p, CMDLINE), "a");
    if (!f) return;
    fprintf(f, "%s\n", line);
    fclose(f);
}

/* Start the daemon and wait until it is really up.
 *
 * The daemon records the end of analog.cmd at start and only reads lines
 * appended after that, so a command written too early is silently dropped.
 * Its first act after that is writing analog.status — therefore: remove the
 * status file, start it, and wait for the file to appear (it PINGs the hook
 * before that, so this also proves the hook answers and iface 10 is free). */
static int start_daemon(int ms) {
    char p[TGC_PATH_MAX];
    unlink(real_path(p, sizeof p, STATUS));
    run("mkdir -p " ODJI "; setsid %s --daemon >" ODJI "/daemon.log 2>&1 &", DAEMON);
    for (int t = 0; t < ms; t += 100) {
        if (tgc_exists(real_path(p, sizeof p, STATUS))) return 1;
        tgc_sleep_ms(100);
    }
    return 0;
}

/* Wait for a file's mtime to change (a scan finishing writes it). */
static int wait_file_change(const char *path, long long since_ms, int ms) {
    char p[TGC_PATH_MAX];
    for (int t = 0; t < ms; t += 200) {
        struct stat sb;
        if (stat(real_path(p, sizeof p, path), &sb) == 0 &&
            (long long)sb.st_mtime * 1000 > since_ms) return 1;
        tgc_sleep_ms(200);
    }
    return 0;
}

/* ---- state --------------------------------------------------------------- */

typedef struct {
    char slot[48];
    int hook, daemon, link;
    int signal_db, hsync;
} state_t;

static void read_state(state_t *st) {
    memset(st, 0, sizeof *st);
    read_line(SLOTFILE, st->slot, sizeof st->slot);
    st->daemon = daemon_running();
    /* iface 10 can be claimed by one process at a time, and the daemon holds
     * it while it runs — so ping only when the daemon is not. A running
     * daemon is itself proof the hook answers: it refuses to start without
     * a successful PING. */
    st->hook = st->daemon ? 1 : run("%s ping >/dev/null 2>&1", USB3CTL) == 0;
    st->signal_db = -110;

    char txt[1024], v[48];
    read_line(STATUS, txt, sizeof txt);
    if (*status_get(txt, "link", v, sizeof v)) st->link = atoi(v);
    if (*status_get(txt, "signal_db", v, sizeof v)) st->signal_db = atoi(v);

    /* the canvas header has the newest numbers: magic,w,h,seq,mode,freq,
     * signal_db,ant_sel,hsync_score, then reserved[7] (64 bytes,
     * struct sdr_canvas_hdr) */
    char p[TGC_PATH_MAX];
    FILE *f = fopen(real_path(p, sizeof p, CANVAS), "rb");
    if (f) {
        unsigned int h[9];
        if (fread(h, sizeof h, 1, f) == 1 && h[0] == 0x5244534fu) {
            st->signal_db = (int)h[6];
            st->hsync = (int)h[8];
            st->link = st->signal_db > -80;
        }
        fclose(f);
    }
}

/* The strongest channel of the last scan. 1 when it was over the noise
 * threshold. Lines are "band ch freq nf rms db hit". */
static int best_scan(int *freq, int *dbm) {
    char p[TGC_PATH_MAX], buf[8192];
    int found = 0, best_db = -200;
    *freq = 0;
    *dbm = -110;
    if (tgc_read(real_path(p, sizeof p, SCANTXT), buf, sizeof buf) < 0) return 0;
    for (char *line = strtok(buf, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        if (line[0] == '#' || !line[0]) continue;
        char band[8] = "", ch[8] = "", fq[16] = "", nf[16] = "", rms[16] = "", db[16] = "", hit[8] = "";
        int n = sscanf(line, "%7s %7s %15s %15s %15s %15s %7s", band, ch, fq, nf, rms, db, hit);
        if (n < 7) continue;
        int d = atoi(db), f = atoi(fq);
        if (!found && hit[0] == '1') { found = 1; best_db = d; *freq = f; }
        else if (!found && d > best_db) { best_db = d; *freq = f; }
    }
    if (*freq) {
        for (int i = 0; i < NBANDS; i++)
            for (int c = 0; c < 8; c++)
                if (BAND_FREQ[i][c] == *freq) { *dbm = best_db; return found; }
    }
    return 0;
}

/* ---- the screen ---------------------------------------------------------- */

enum { I_BAND, I_CHAN, I_TUNE, I_SCAN, I_LINK, I_STATUS, NITEMS };

int main(void) {
    tgc_log_echo(1);
    tgc_log('I', "analog", "control screen");

    tg_ui *ui = tg_ui_open_popup("analog");
    if (!ui) { fprintf(stderr, "analog: the display is not available\n"); return 1; }

    int band = 0, chan = 4;                 /* R5, 5806 MHz: a common VTX channel */
    int sel = 0;
    const char *note = NULL;
    int note_failed = 0;
    char scan_note[48] = "not scanned yet";

    for (;;) {
        state_t st;
        read_state(&st);
        int mhz = BAND_FREQ[band][chan];

        char d_band[48], d_chan[48], d_tune[96], d_scan[64], d_link[64], d_status[160];
        char v_band[16], v_chan[16], v_tune[16], v_scan[16], v_link[16], v_status[48];
        snprintf(d_band, sizeof d_band, "%s", BAND_DETAIL[band]);
        snprintf(d_chan, sizeof d_chan, "%d MHz · channel %d of 8", mhz, chan + 1);
        snprintf(d_tune, sizeof d_tune, st.hook ? "tune the receiver to %d MHz" : "needs the hook", mhz);
        snprintf(d_scan, sizeof d_scan, "%s", scan_note);
        snprintf(d_link, sizeof d_link, st.daemon ? "stop and restore stock O4" : "start s2_sdr_daemon");
        snprintf(d_status, sizeof d_status, "%s · hook %s · daemon %s",
                 st.slot[0] ? st.slot : "slot unknown", st.hook ? "answers" : "not loaded",
                 st.daemon ? "running" : "stopped");

        snprintf(v_band, sizeof v_band, "%s", BAND_NAME[band]);
        snprintf(v_chan, sizeof v_chan, "ch %d", chan + 1);
        snprintf(v_tune, sizeof v_tune, "%d", mhz);
        snprintf(v_scan, sizeof v_scan, "%s", "");
        snprintf(v_link, sizeof v_link, "%s", st.daemon ? "Stop" : "Start");
        snprintf(v_status, sizeof v_status, "%d dBm · sync %d%%",
                 st.signal_db, st.hsync > 100 ? 100 : st.hsync);

        const tg_ui_item items[NITEMS] = {
            { "Band", d_band, v_band, TG_ITEM_CHOICE, 0, 0, 0 },
            { "Channel", d_chan, v_chan, TG_ITEM_CHOICE, 0, 0, 0 },
            { "Tune", d_tune, v_tune, TG_ITEM_LINK, 0, 0, 0 },
            { "Scan all bands", d_scan, v_scan, TG_ITEM_LINK, 0, 0, 0 },
            { st.daemon ? "Stop receiving" : "Start receiving", d_link, v_link, TG_ITEM_LINK, 0, 0, 0 },
            { "Status", d_status, v_status, TG_ITEM_TEXT, 0, 0, 0 },
        };

        if (note) tg_ui_note(ui, note, note_failed);
        tg_ui_list(ui, "Analog FPV", "5.8 GHz receive · OpenDJI Sparrow2", items, NITEMS, sel,
                   st.hook ? "Up/Down choose · Left/Right change · OK act · Back close"
                           : "Hook not loaded: run s2_ap_bringup.py on a PC · Back close");
        tg_ui_present(ui);

        note = NULL;
        int k = tg_ui_key(ui, -1);
        if (k == TG_UI_EXIT || k == TG_UI_BACK) break;
        if (k == TG_UI_UP)   sel = (sel + NITEMS - 1) % NITEMS;
        if (k == TG_UI_DOWN) sel = (sel + 1) % NITEMS;

        if (sel == I_BAND && (k == TG_UI_LEFT || k == TG_UI_RIGHT)) {
            band = (band + (k == TG_UI_RIGHT ? 1 : NBANDS - 1)) % NBANDS;
        } else if (sel == I_CHAN && (k == TG_UI_LEFT || k == TG_UI_RIGHT)) {
            chan = (chan + (k == TG_UI_RIGHT ? 1 : 7)) % 8;
        } else if (k == TG_UI_OK) {
            if (sel == I_TUNE) {
                if (!st.hook) { note = "Load the hook first"; note_failed = 1; }
                else {
                    tg_ui_message(ui, "Tuning…", "the picture appears when sync locks");
                    tg_ui_present(ui);
                    if (!st.daemon && !start_daemon(8000)) {
                        note = "The daemon did not start";
                        note_failed = 1;
                    } else {
                        char line[96];
                        snprintf(line, sizeof line, "set-mode analog band %s ch %d freq %d",
                                 BAND_NAME[band], chan + 1, mhz);
                        send_cmd(line);
                        note = "Tuned";
                    }
                }
            } else if (sel == I_SCAN) {
                if (!st.hook) { note = "Load the hook first"; note_failed = 1; }
                else {
                    tg_ui_message(ui, "Scanning…", "68 channels across every band");
                    tg_ui_present(ui);
                    /* iface 10 takes one owner, so the running daemon does the
                     * sweep itself ("search all" in analog.cmd) and writes
                     * scan-results.txt; we wait for that file to change. */
                    if (!st.daemon && !start_daemon(8000)) {
                        note = "The daemon did not start";
                        note_failed = 1;
                    } else {
                        char p[TGC_PATH_MAX];
                        struct stat sb;
                        long long since = stat(real_path(p, sizeof p, SCANTXT), &sb) == 0
                                          ? (long long)sb.st_mtime * 1000 : 0;
                        send_cmd("search all");
                        if (!wait_file_change(SCANTXT, since, 40000)) {
                            snprintf(scan_note, sizeof scan_note, "the scan timed out");
                            note = "Scan timed out";
                            note_failed = 1;
                        } else {
                            int f = 0, db = -110;
                            int hit = best_scan(&f, &db);
                            if (f) {
                                for (int i = 0; i < NBANDS; i++)
                                    for (int c = 0; c < 8; c++)
                                        if (BAND_FREQ[i][c] == f) { band = i; chan = c; }
                                snprintf(scan_note, sizeof scan_note, "%s%d dBm at %d MHz",
                                         hit ? "signal " : "strongest ", db, f);
                                note = hit ? "Found a signal" : "Nothing strong";
                                note_failed = !hit;
                            } else {
                                snprintf(scan_note, sizeof scan_note, "no channels scanned");
                                note = "Scan failed";
                                note_failed = 1;
                            }
                        }
                    }
                }
            } else if (sel == I_LINK) {
                if (st.daemon) {
                    run("pkill -f '%s --daemon' 2>/dev/null", DAEMON);
                    /* the daemon holds iface 10 until it exits: restore after */
                    if (!daemon_gone(3000)) {
                        note = "The daemon did not stop";
                        note_failed = 1;
                    } else {
                        run("%s restore >/dev/null 2>&1", USB3CTL);
                        note = "Stopped · digital restored";
                    }
                } else if (!st.hook) {
                    note = "Load the hook first";
                    note_failed = 1;
                } else if (!start_daemon(8000)) {
                    note = "The daemon did not start";
                    note_failed = 1;
                } else {
                    note = "Receiving";
                }
            }
        }
    }

    tg_ui_close(ui);
    return 0;
}
