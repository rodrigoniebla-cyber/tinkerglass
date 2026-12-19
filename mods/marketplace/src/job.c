// One install, as the transaction a host runs: download every target's archive, check it against
// the proxy's digest, unpack and check it against its own release.json, build the next version's
// tree in an upload stage and let the running tgd commit it — so /vendor is written by tgd alone —
// then switch the running session to it and settle it once it reports healthy, or revert.
//
// The job is a copy of this program under data/marketplace/: the switch stops every program that
// runs from the install area, and the job must outlive that to settle or revert the version it
// installed.
// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "mp.h"

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}

/* Run a program, capturing what it prints; its exit status in *status. */
static int run_capture(char *const argv[], char *out, size_t n, int *status) {
    int fds[2];
    if (pipe(fds) < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[0]);
        close(fds[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(fds[1]);
    size_t used = 0;
    for (;;) {
        ssize_t r = read(fds[0], out + used, n - 1 - used);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        used += (size_t)r;
        if (used + 1 >= n) {
            char junk[512];
            while (read(fds[0], junk, sizeof junk) > 0) {}
            break;
        }
    }
    close(fds[0]);
    out[used] = 0;
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (status) *status = st;
    return 0;
}

/* tgd prints one JSON object: the last line that starts with '{'. */
static mp_jval *answer_of(const char *out) {
    const char *line = NULL;
    size_t len = 0;
    for (const char *p = out; *p;) {
        const char *nl = strchr(p, '\n');
        size_t k = nl ? (size_t)(nl - p) : strlen(p);
        if (k && p[0] == '{') { line = p; len = k; }
        if (!nl) break;
        p = nl + 1;
    }
    if (!line) return NULL;
    char err[MP_ERR] = "";
    return mp_json_parse(line, len, err, sizeof err);
}

static int jbool(const mp_jval *o, const char *key) {
    const mp_jval *v = mp_json_get(o, key);
    return v && v->t == MP_BOOL && v->b;
}

static int tgd_answer(mp_jval *a, mp_jval **j, char *err, size_t n) {
    if (!a) { snprintf(err, n, "tgd gave no answer"); return -1; }
    if (!jbool(a, "ok")) {
        const char *why = mp_json_str(a, "error");
        snprintf(err, n, "%s", why ? why : "tgd refused");
        mp_json_free(a);
        return -1;
    }
    *j = a;
    return 0;
}

/* `<current>/bin/tgd <args…>` */
static int tgd_call(char *const args[], mp_jval **j, char *err, size_t n) {
    char bin[MP_PATH];
    mp_current_path(bin, sizeof bin, TG_FILE_TGD);
    char *argv[8];
    int k = 0;
    argv[k++] = bin;
    for (; *args && k < 7; args++) argv[k++] = *args;
    argv[k] = NULL;
    char out[4096];
    int st = 0;
    if (run_capture(argv, out, sizeof out, &st) < 0) { snprintf(err, n, "cannot run tgd: %s", strerror(errno)); return -1; }
    return tgd_answer(answer_of(out), j, err, n);
}

/* The proxy's archive route (docs/mod-proxy.md): the repository's path under the proxy, then the
 * release, mod and digest the listing gave. */
static int archive_url(const mp_target *t, char *out, size_t n) {
    static const char *const github = "https://github.com/";
    if (strncmp(t->source, github, strlen(github))) return -1;
    int k = snprintf(out, n, "%s/repos/github.com/%s/-/releases/%s/mods/%s/variants/%s/archive", TG_MOD_PROXY,
                     t->source + strlen(github), t->tag, t->id, t->sha);
    return k > 0 && (size_t)k < n ? 0 : -1;
}

/* The session's file: "mode=… tgd=<pid> ui=<pid> started=<ms> healthy=0|1 dir=<dir>"; it counts
 * while the session holds its lock (tgc_session_running). */
typedef struct {
    int running, healthy;
    char dir[128];
} session_t;

static void session_read(session_t *s) {
    memset(s, 0, sizeof *s);
    char lock[MP_PATH], path[MP_PATH], line[256];
    snprintf(lock, sizeof lock, "%s/%s.lock", TG_PATH_RUN, TG_FILE_SESSION);
    int fd = open(lock, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        s->running = flock(fd, LOCK_SH | LOCK_NB) < 0 && errno == EWOULDBLOCK;
        close(fd);
    }
    snprintf(path, sizeof path, "%s/%s", TG_PATH_RUN, TG_FILE_SESSION);
    if (mp_read(path, line, sizeof line) < 0) return;
    const char *h = strstr(line, "healthy="), *d = strstr(line, " dir=");
    s->healthy = h && h[8] == '1';
    if (d) {
        d += 5;
        size_t k = strcspn(d, " \r\n");
        if (k >= sizeof s->dir) k = sizeof s->dir - 1;
        memcpy(s->dir, d, k);
        s->dir[k] = 0;
    }
}

static void state(const char *phase, const char *tone, const char *value, const char *detail) {
    mp_job_state(phase, tone, value, detail);
}

/* Ask the running session to switch to the installed version; 1 when it took the request. */
static int request_switch(void) {
    char p[MP_PATH];
    snprintf(p, sizeof p, "%s/%s", TG_PATH_RUN, TG_FILE_SWITCH_REQ);
    if (mp_write(p, "switch\n", 7, 0644) < 0) return 0;
    for (int i = 0; i < 30; i++) {
        sleep_ms(100);
        if (!mp_exists(p)) return 1;
    }
    unlink(p);
    return 0;
}

/* Whether the platform starts at power-on: the marker tgd plants when armed. */
static int boot_armed(void) {
    char p[MP_PATH];
    snprintf(p, sizeof p, "%s/%s", TG_PATH_STATE, TG_FILE_ARMED);
    return mp_exists(p);
}

/* The new version's health: the session runs it and reports healthy=1. tgd's own check comes
 * TG_LIMIT_HEALTH_CHECK_S after the UI starts, so the wait is that plus the settle budget. */
static int wait_healthy(const char *dir, int settle_s) {
    long long t0 = now_ms();
    long long deadline = (long long)(TG_LIMIT_HEALTH_CHECK_S + settle_s) * 1000;
    session_t s;
    for (;;) {
        long long gone = now_ms() - t0;
        session_read(&s);
        if (s.running && s.healthy && !strcmp(s.dir, dir)) return 0;
        if (gone > deadline) return -1;
        char value[64];
        snprintf(value, sizeof value, "%lld s", gone / 1000);
        state("health", "blue", value, "waiting for the new version");
        sleep_ms(TG_INSTALL_POLL_MS);
    }
}

int mp_job_run(const char *plan_path) {
    mp_plan plan;
    mp_installed in;
    mp_release *rels = NULL;
    char err[MP_ERR] = "";
    char stage[MP_PATH] = "", install_id[33] = "", newdir[96] = "", previous[96] = "";
    int rc = -1;

    memset(&plan, 0, sizeof plan);
    memset(&in, 0, sizeof in);
    signal(SIGPIPE, SIG_IGN);
    state("start", "blue", "Starting", "");

    if (mp_plan_read(&plan, plan_path, err, sizeof err) < 0) goto failed;
    if (mp_installed_is_ram()) {
        snprintf(err, sizeof err, "the mods run from a RAM try; restart the goggles to install for good");
        goto failed;
    }
    if (mp_installed_read(&in, TG_PATH_CURRENT, err, sizeof err) < 0) goto failed;
    {
        session_t s;
        session_read(&s);
        if (!s.running) {
            snprintf(err, sizeof err, "the mods are not running; start them from the menu, then install");
            goto failed;
        }
    }

    /* every archive first: a plan whose downloads do not all check out changes nothing */
    char ca[MP_PATH], dl[MP_PATH];
    mp_current_path(ca, sizeof ca, TG_PROXY_CA);
    mp_data_path(dl, sizeof dl, TG_MARKET_DOWNLOADS);
    if (mp_mkdirs(dl, TG_TREE_DATA_MODE) < 0) {
        snprintf(err, sizeof err, "cannot create %s: %s", dl, strerror(errno));
        goto failed;
    }
    rels = calloc((size_t)plan.n, sizeof *rels);
    if (!rels) { snprintf(err, sizeof err, "out of memory"); goto failed; }
    for (int i = 0; i < plan.n; i++) {
        const mp_target *t = &plan.t[i];
        char value[64], detail[200], url[400], dir[MP_PATH], zip[MP_PATH];
        snprintf(value, sizeof value, "%d of %d", i + 1, plan.n);
        snprintf(detail, sizeof detail, "%s %s", t->id, t->version);
        state("download", "blue", value, detail);
        if (archive_url(t, url, sizeof url) < 0) {
            snprintf(err, sizeof err, "%s is not a GitHub repository", t->source);
            goto failed;
        }
        snprintf(dir, sizeof dir, "%s/%s-%.8s", dl, t->id, t->sha);
        snprintf(zip, sizeof zip, "%s/archive.zip", dir);
        mp_rm_rf(dir);
        if (mp_mkdirs(dir, TG_TREE_DATA_MODE) < 0) {
            snprintf(err, sizeof err, "cannot create %s: %s", dir, strerror(errno));
            goto failed;
        }
        mp_log('I', "marketplace", "downloading %s %s (%lld KB)", t->id, t->version, t->size / 1024);
        if (mp_http_get_file(url, ca, zip, err, sizeof err) < 0) goto failed;
        char hex[65];
        long long size = 0;
        if (mp_sha256_file(zip, hex, &size) < 0) {
            snprintf(err, sizeof err, "cannot read the archive of %s", t->id);
            goto failed;
        }
        if (strcmp(hex, t->sha)) {
            snprintf(err, sizeof err, "the archive of %s does not match the catalog's digest", t->id);
            goto failed;
        }
        if (mp_zip_extract(zip, dir, err, sizeof err) < 0) goto failed;
        unlink(zip);
        if (mp_release_read(&rels[i], dir, t->id, t->version, err, sizeof err) < 0) {
            mp_rm_rf(dir);
            goto failed;
        }
        snprintf(rels[i].source, sizeof rels[i].source, "%s", t->source);
        snprintf(rels[i].tag, sizeof rels[i].tag, "%s", t->tag);
        snprintf(rels[i].sha, sizeof rels[i].sha, "%s", t->sha);
        rels[i].release_id = t->release_id;
        rels[i].asset_id = t->asset_id;
        mp_log('I', "marketplace", "%s %s checked (%d files)", t->id, t->version, rels[i].files.n);
    }

    /* the next version's tree, in the platform's upload area: tgd takes it from there */
    state("build", "blue", "Building", plan.n == 1 ? plan.t[0].id : "the new version");
    {
        unsigned char rnd[8];
        if (getentropy(rnd, sizeof rnd) < 0) { snprintf(err, sizeof err, "no randomness for the stage name"); goto failed; }
        char hex[17];
        for (size_t i = 0; i < sizeof rnd; i++) snprintf(hex + 2 * i, 3, "%02x", rnd[i]);
        snprintf(stage, sizeof stage, "%s/%s", TG_PATH_UPLOADS, hex);
    }
    {
        char dir[96];
        if (mp_stage_build(stage, &in, rels, plan.n, dir, sizeof dir, err, sizeof err) < 0) goto failed;
        mp_log('I', "marketplace", "stage %s for %s", stage, dir);
    }

    state("commit", "blue", "Installing", "the new version is written now");
    int boot_start = 0;
    {
        mp_jval *j = NULL;
        char *args[] = { "commit", stage, NULL };
        if (tgd_call(args, &j, err, sizeof err) < 0) goto failed;
        const char *id = mp_json_str(j, "install_id"), *d = mp_json_str(j, "dir"), *p = mp_json_str(j, "previous");
        if (!id || strlen(id) != 32 || !d) {
            mp_json_free(j);
            snprintf(err, sizeof err, "tgd committed without an install ID: not switching, settling or reverting it");
            goto failed;
        }
        snprintf(install_id, sizeof install_id, "%s", id);
        snprintf(newdir, sizeof newdir, "%s", d);
        if (p) snprintf(previous, sizeof previous, "%s", p);
        boot_start = jbool(j, "boot_start");
        mp_json_free(j);
    }
    stage[0] = 0;
    mp_log('I', "marketplace", "committed %s (%s)", newdir, install_id);

    /* the running session switches in place: no stock UI in between, and the job survives it */
    state("switch", "blue", "Restarting", newdir);
    {
        session_t s;
        int switched = request_switch();
        for (int i = 0; switched && i < 80; i++) {
            sleep_ms(TG_INSTALL_POLL_MS);
            session_read(&s);
            if (!strcmp(s.dir, newdir)) break;
        }
        if (!switched || strcmp(s.dir, newdir)) {
            /* a session that does not take the request: stop it and start it again, as a host does */
            mp_log('W', "marketplace", "the running session did not switch; restarting it");
            mp_jval *j = NULL;
            char why[MP_ERR];
            char *stop[] = { "stop", NULL };
            if (tgd_call(stop, &j, why, sizeof why) < 0) mp_log('W', "marketplace", "stop: %s", why);
            else mp_json_free(j);
            char bin[MP_PATH];
            mp_current_path(bin, sizeof bin, TG_FILE_TGD);
            char *argv[] = { bin, "start", "--detach", NULL };
            char out[512];
            int st = 0;
            run_capture(argv, out, sizeof out, &st);
        }
    }

    if (wait_healthy(newdir, TG_INSTALL_SETTLE_S) < 0) {
        snprintf(err, sizeof err, "the new version did not become healthy; the previous one comes back");
        goto failed;
    }

    /* settled: tgd marks the install good, prunes the previous version and keeps boot start as it was */
    {
        mp_jval *j = NULL;
        char why[MP_ERR];
        char *args[] = { "settle", newdir, install_id, boot_start && boot_armed() ? "arm" : "disarm", NULL };
        if (tgd_call(args, &j, why, sizeof why) < 0) mp_log('W', "marketplace", "settle: %s", why);
        else mp_json_free(j);
    }
    {
        char value[128], detail[64];
        if (plan.n == 1) {
            snprintf(value, sizeof value, "%s %s", plan.t[0].id, plan.t[0].version);
            snprintf(detail, sizeof detail, "%s", plan.t[0].update ? "updated" : "installed");
        } else {
            snprintf(value, sizeof value, "%d mods", plan.n);
            snprintf(detail, sizeof detail, "installed and updated");
        }
        state("done", "green", value, detail);
        mp_log('I', "marketplace", "%s is installed and healthy", newdir);
    }
    rc = 0;
    goto done;

failed:
    mp_log('E', "marketplace", "install failed: %s", err);
    state("failed", "red", "Install failed", err);
    if (stage[0]) mp_rm_rf(stage);
    /* an unpacked release that never reached a stage has no owner left */
    {
        char dl[MP_PATH];
        mp_data_path(dl, sizeof dl, TG_MARKET_DOWNLOADS);
        mp_rm_rf(dl);
    }
    /* a committed version that did not become healthy goes back to the one before it */
    if (install_id[0] && previous[0]) {
        mp_jval *j = NULL;
        char why[MP_ERR];
        char *args[] = { "revert", newdir, install_id, previous, NULL };
        mp_log('W', "marketplace", "reverting to %s", previous);
        if (tgd_call(args, &j, why, sizeof why) < 0) mp_log('E', "marketplace", "revert: %s", why);
        else mp_json_free(j);
    }
done:
    if (rels) for (int i = 0; i < plan.n; i++) mp_release_free(&rels[i]);
    free(rels);
    mp_installed_free(&in);
    /* the archives' scratch dirs go once the stage has taken what it needs from them */
    {
        char dl[MP_PATH];
        mp_data_path(dl, sizeof dl, TG_MARKET_DOWNLOADS);
        mp_rm_rf(dl);
    }
    return rc;
}

/* Start the job in a copy of this program under data/: the switch stops everything that runs from
 * the install area, and the job has to outlive it to settle or revert what it installed. */
int mp_job_start(const char *plan_path) {
    char dir[MP_PATH], copy[MP_PATH];
    snprintf(dir, sizeof dir, "%s/%s", TG_PATH_DATA, MP_MOD);
    if (mp_mkdirs(dir, TG_TREE_DATA_MODE) < 0) return -1;
    mp_data_path(copy, sizeof copy, TG_MARKET_JOB_COPY);
    if (mp_copy("/proc/self/exe", copy, 0755) < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (fork() != 0) _exit(0);
        setsid();
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, 0);
            dup2(nul, 1);
            dup2(nul, 2);
            if (nul > 2) close(nul);
        }
        execl(copy, copy, "--job", plan_path, (char *)NULL);
        _exit(127);
    }
    waitpid(pid, NULL, 0);
    return 0;
}
