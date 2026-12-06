// SPDX-License-Identifier: AGPL-3.0-or-later
/* `up` brings a link up, then leaves a process of the same name behind (the holder, its pid in the state
 * file) that takes it down on SIGTERM (`down`, or tgd stopping the session) or when the link's daemon dies.
 * State file format and exit codes: README. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "net_internal.h"
#include "tg_contract.h"

enum { EXIT_FAIL = 1, EXIT_USAGE = 2, EXIT_OFF = 3 };
enum { ST_NONE, ST_STARTING, ST_UP };

typedef struct {
    int kind;
    char link[16];
    char mode[8];
    long pid;
    unsigned long long start;   /* the holder's start time: a pid alone can be reused */
    char ifname[IFNAMSIZ];
    char address[INET_ADDRSTRLEN];
    char ssid[64];
    long since;
} state_t;

static volatile sig_atomic_t g_stop;
static FILE *g_log;

static void on_term(int sig) { (void)sig; g_stop = 1; }

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fprintf(stderr, "network: %s\n", b);
    if (g_log) {
        fprintf(g_log, "%lld %s\n", (long long)time(NULL), b);
        fflush(g_log);
    }
}

static void log_open(void) {
    char p[NET_PATH_MAX], old[NET_PATH_MAX + 4];
    sys_run_path(p, sizeof p, TG_NETWORK_LOG_FILE);
    snprintf(old, sizeof old, "%s.1", p);
    rename(p, old);
    g_log = fopen(p, "we");
}

static void state_path(char *out, size_t n) { sys_run_path(out, n, TG_NETWORK_STATE_FILE); }

/* the process the state file names, not a later one that got its pid */
static int proc_is_holder(const state_t *s) {
    char p[64], b[32];
    snprintf(p, sizeof p, "/proc/%ld/comm", s->pid);
    int n = sys_read(p, b, sizeof b);
    if (n <= 0 || !s->start) return 0;
    b[strcspn(b, "\r\n")] = 0;
    return !strcmp(b, TG_NETWORK_MOD) && proc_start("/proc", (pid_t)s->pid) == s->start && kill((pid_t)s->pid, 0) == 0;
}

static int state_read(state_t *s) {
    char p[NET_PATH_MAX], text[1024];
    memset(s, 0, sizeof *s);
    state_path(p, sizeof p);
    if (sys_read(p, text, sizeof text) < 0) return ST_NONE;
    for (char *l = strtok(text, "\n"); l; l = strtok(NULL, "\n")) {
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq++ = 0;
        if (!strcmp(l, "state")) s->kind = !strcmp(eq, "up") ? ST_UP : !strcmp(eq, "starting") ? ST_STARTING : ST_NONE;
        else if (!strcmp(l, "link")) snprintf(s->link, sizeof s->link, "%s", eq);
        else if (!strcmp(l, "mode")) snprintf(s->mode, sizeof s->mode, "%s", eq);
        else if (!strcmp(l, "pid")) s->pid = strtol(eq, NULL, 10);
        else if (!strcmp(l, "start")) s->start = strtoull(eq, NULL, 10);
        else if (!strcmp(l, "interface")) snprintf(s->ifname, sizeof s->ifname, "%s", eq);
        else if (!strcmp(l, "address")) snprintf(s->address, sizeof s->address, "%s", eq);
        else if (!strcmp(l, "ssid")) snprintf(s->ssid, sizeof s->ssid, "%s", eq);
        else if (!strcmp(l, "since")) s->since = strtol(eq, NULL, 10);
    }
    return s->kind;
}

/* a state whose holder is gone is no state */
static int state_live(state_t *s) {
    int k = state_read(s);
    if (k == ST_NONE || !proc_is_holder(s)) return ST_NONE;
    return k;
}

static const char *kind_name(int k) { return k == ST_UP ? "up" : k == ST_STARTING ? "starting" : "down"; }

/* the state file, which also has the holder's start time; what the commands print does not */
static int state_text(char *b, size_t n, const state_t *s, int file) {
    int k = snprintf(b, n, "state=%s\nlink=%s\nmode=%s\npid=%ld\n", kind_name(s->kind), s->link, s->mode, s->pid);
    if (file && k > 0 && (size_t)k < n) k += snprintf(b + k, n - (size_t)k, "start=%llu\n", s->start);
    if (k > 0 && (size_t)k < n)
        k += snprintf(b + k, n - (size_t)k, "interface=%s\naddress=%s\nssid=%s\nsince=%ld\n", s->ifname, s->address, s->ssid, s->since);
    return k;
}

static int state_store(const state_t *s, int exclusive) {
    char p[NET_PATH_MAX], tmp[NET_PATH_MAX + 24], text[1024];
    int len = state_text(text, sizeof text, s, 1);
    state_path(p, sizeof p);
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", p, (int)getpid());
    if (sys_write(tmp, 0644, text, (size_t)len) < 0) return -1;
    /* the file appears complete or not at all: link() fails with EEXIST where rename() would replace */
    int rc = exclusive ? link(tmp, p) : rename(tmp, p);
    int e = errno;
    if (rc < 0 || exclusive) unlink(tmp);
    errno = e;
    return rc;
}

/* One `up` or `down` at a time decides what the state file means: a stale state is removed and a new one
 * created under this lock, so two callers cannot both reserve the link. -1 when stopped or it cannot be taken. */
static int lock_take(void) {
    char p[NET_PATH_MAX + 8];
    state_path(p, sizeof p);
    strncat(p, ".lock", sizeof p - strlen(p) - 1);
    int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    while (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        if (errno != EWOULDBLOCK && errno != EINTR) { close(fd); return -1; }
        if (g_stop) { close(fd); return -1; }
        sys_nap(50);
    }
    return fd;
}

static void state_remove(void) {
    char p[NET_PATH_MAX];
    state_path(p, sizeof p);
    unlink(p);
}

static void install_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}

static void print_state(const state_t *s, const char *extra) {
    char b[1024];
    state_text(b, sizeof b, s, 0);
    fputs(b, stdout);
    if (extra) fputs(extra, stdout);
    fflush(stdout);
}

static void hold(state_t *s, const net_link_t *link, net_mode_t mode) {
    sys_stop_on(&g_stop);
    long long next = sys_ms() + TG_NETWORK_HOLD_POLL_MS;
    int replaced = 0;
    while (!g_stop) {
        sys_nap(200);
        if (g_stop || sys_ms() < next) continue;
        next = sys_ms() + TG_NETWORK_HOLD_POLL_MS;
        state_t cur;
        int k = state_read(&cur);
        if (k != ST_NONE && cur.pid != getpid()) {
            replaced = 1;
            break;
        }
        if (k == ST_NONE) break;
        if (!wifi_dry_run() && !link->alive(mode)) {
            say("%s %s: its daemon is gone, taking it down", s->link, s->mode);
            break;
        }
    }
    if (!replaced) {
        link->down();
        state_remove();
    }
    _exit(0);
}

/* 0 and the state printed; 1 failed; 3 the mode is off */
static int cmd_up(const char *want) {
    net_cfg_t cfg;
    state_t s;
    install_handlers();
    log_open();
    char dir[NET_PATH_MAX];
    sys_run_path(dir, sizeof dir, "");
    sys_mkdirs(dir, 0771);
    for (int tries = 0;; tries++) {
        int lock = lock_take();
        if (lock < 0) {
            say(g_stop ? "stopped" : "cannot lock the network state: %s", strerror(errno));
            return EXIT_FAIL;
        }
        int k = state_live(&s);
        if (k == ST_UP) {
            close(lock);
            if (want && strcmp(want, s.mode)) {
                say("already up as %s: run `network down` before `network up %s`", s.mode, want);
                return EXIT_FAIL;
            }
            print_state(&s, "changed=0\n");
            return 0;
        }
        if (k == ST_STARTING) {
            close(lock);
            long long end = sys_ms() + 3 * TG_WIFI_JOIN_ASSOC_MS;
            while (state_live(&s) == ST_STARTING && sys_ms() < end && !g_stop) sys_nap(200);
            if (g_stop) return EXIT_FAIL;
            continue;
        }
        if (tries > 20) {
            close(lock);
            return EXIT_FAIL;
        }
        net_config(&cfg);
        if (want) cfg.mode = mode_parse(want);
        const net_link_t *link = link_of(cfg.mode);
        if (!link) {
            close(lock);
            say("mode is off: set Mode in the Network settings, or run `network up ap` or `network up join`");
            return EXIT_OFF;
        }
        state_t mine = { .kind = ST_STARTING, .pid = getpid(), .start = proc_start("/proc", getpid()), .since = (long)time(NULL) };
        snprintf(mine.link, sizeof mine.link, "%s", link->name);
        snprintf(mine.mode, sizeof mine.mode, "%s", mode_name(cfg.mode));
        snprintf(mine.ssid, sizeof mine.ssid, "%s", cfg.ssid);
        if (state_store(&mine, 1) < 0) {
            state_t other;
            if (errno == EEXIST && state_live(&other) == ST_NONE) state_remove();
            close(lock);
            continue;
        }
        close(lock);
        char err[400];
        net_addr_t addr;
        int rc = link->up(&cfg, &g_stop, &addr, err, sizeof err);
        if (rc == 0 && g_stop) {
            link->down();
            rc = -1;
        }
        if (rc) {
            state_remove();
            say("%s", g_stop ? "stopped while the link came up" : err);
            return EXIT_FAIL;
        }
        snprintf(mine.ifname, sizeof mine.ifname, "%s", addr.ifname);
        snprintf(mine.address, sizeof mine.address, "%s", addr.ip);
        mine.kind = ST_UP;
        /* From here a stop must reach whoever holds the link: block it, so it is neither lost in the fork nor
         * missed between the check and the handoff, and act on it once the holder runs. */
        sigset_t stopsig, before;
        sigemptyset(&stopsig);
        sigaddset(&stopsig, SIGTERM);
        sigaddset(&stopsig, SIGINT);
        sigprocmask(SIG_BLOCK, &stopsig, &before);
        if (g_stop) {
            link->down();
            state_remove();
            say("stopped while the link came up");
            return EXIT_FAIL;
        }
        int pfd[2];
        if (pipe2(pfd, O_CLOEXEC) < 0) {
            link->down();
            state_remove();
            say("pipe: %s", strerror(errno));
            return EXIT_FAIL;
        }
        pid_t pid = fork();
        if (pid < 0) {
            link->down();
            state_remove();
            say("fork: %s", strerror(errno));
            return EXIT_FAIL;
        }
        if (pid == 0) {
            setsid();
            int nul = open("/dev/null", O_RDWR);
            if (nul >= 0) {
                dup2(nul, 0);
                dup2(nul, 1);
                dup2(nul, 2);
            }
            mine.pid = getpid();
            mine.start = proc_start("/proc", getpid());
            char ok = state_store(&mine, 0) == 0;
            if (write(pfd[1], &ok, 1) < 0) {}
            close(pfd[1]);
            if (!ok) {
                link->down();
                _exit(1);
            }
            /* a stop that arrived since the fork is delivered here and ends hold() at once */
            sigprocmask(SIG_SETMASK, &before, NULL);
            hold(&mine, link, cfg.mode);
        }
        close(pfd[1]);
        char ok = 0;
        ssize_t got;
        while ((got = read(pfd[0], &ok, 1)) < 0 && errno == EINTR) {}
        close(pfd[0]);
        if (got != 1 || !ok) {
            kill(pid, SIGTERM);
            say("the process that holds the link up did not start");
            return EXIT_FAIL;
        }
        sigprocmask(SIG_SETMASK, &before, NULL);       /* a stop that came meanwhile is delivered now */
        if (g_stop) {
            kill(pid, SIGTERM);        /* the holder takes the link down; wait for it so nothing is left behind */
            for (long long end = sys_ms() + TG_NETWORK_STOP_WAIT_MS; sys_ms() < end && waitpid(pid, NULL, WNOHANG) == 0;) usleep(50000);
            say("stopped while the link came up");
            return EXIT_FAIL;
        }
        mine.pid = pid;
        say("up %s %s on %s, address %s", mine.link, mine.mode, mine.ifname, mine.address);
        print_state(&mine, "changed=1\n");
        return 0;
    }
}

static int cmd_down(void) {
    state_t s;
    install_handlers();
    log_open();
    int lock = lock_take();         /* best effort: without a run directory there is nothing to serialize */
    int live = state_live(&s) != ST_NONE;
    if (live) {
        kill((pid_t)s.pid, SIGTERM);
        long long end = sys_ms() + TG_NETWORK_STOP_WAIT_MS;
        while (proc_is_holder(&s) && sys_ms() < end) usleep(50000);
        if (proc_is_holder(&s)) kill((pid_t)s.pid, SIGKILL);
    }
    links_down();
    state_remove();
    if (lock >= 0) close(lock);
    puts(live ? "down" : "already down");
    return 0;
}

static void json_text(const char *k, const char *v, const char *sep) {
    if (!*v) {
        printf("\"%s\":null%s", k, sep);
        return;
    }
    printf("\"%s\":\"", k);
    for (const unsigned char *p = (const unsigned char *)v; *p; p++) {
        if (*p == '"' || *p == '\\') printf("\\%c", *p);
        else if (*p < 0x20) printf("\\u%04x", *p);
        else putchar(*p);
    }
    printf("\"%s", sep);
}

static void json_int(const char *k, int has, long v) {
    if (has) printf("\"%s\":%ld,", k, v);
    else printf("\"%s\":null,", k);
}

static int cmd_status(int json) {
    state_t s;
    net_cfg_t cfg;
    int k = state_live(&s);
    if (k == ST_NONE) memset(&s, 0, sizeof s);
    s.kind = k;
    if (k == ST_UP && !wifi_dry_run()) {
        char now[INET_ADDRSTRLEN];
        if (iface_addr(s.ifname, now, sizeof now) == 0) snprintf(s.address, sizeof s.address, "%s", now);
        else s.address[0] = 0;
    }
    net_config(&cfg);
    const char *configured = mode_name(cfg.mode);
    if (!json) {
        char extra[64];
        snprintf(extra, sizeof extra, "configured=%s\n", configured);
        print_state(&s, extra);
        return 0;
    }
    putchar('{');
    json_text("state", kind_name(k), ",");
    json_text("link", s.link, ",");
    json_text("mode", s.mode, ",");
    json_int("pid", k != ST_NONE, s.pid);
    json_text("interface", s.ifname, ",");
    json_text("address", s.address, ",");
    json_text("ssid", s.ssid, ",");
    json_int("since", k != ST_NONE, s.since);
    json_text("configured", configured, "}\n");
    return 0;
}

static int cmd_toggle(void) {
    state_t s;
    return state_live(&s) != ST_NONE ? cmd_down() : cmd_up(NULL);
}

int net_cli(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "";
    if (!strcmp(cmd, "up") && argc == 2) return cmd_up(NULL);
    if (!strcmp(cmd, "up") && argc == 3 && (!strcmp(argv[2], "ap") || !strcmp(argv[2], "join"))) return cmd_up(argv[2]);
    if (!strcmp(cmd, "down") && argc == 2) return cmd_down();
    if (!strcmp(cmd, "toggle") && argc == 2) return cmd_toggle();
    if (!strcmp(cmd, "status") && argc == 2) return cmd_status(0);
    if (!strcmp(cmd, "status") && argc == 3 && !strcmp(argv[2], "--json")) return cmd_status(1);
    fprintf(stderr, "usage: network up [ap|join] | down | status [--json] | toggle\n");
    return EXIT_USAGE;
}
