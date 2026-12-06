// SPDX-License-Identifier: AGPL-3.0-or-later
/* Paths, files, commands and processes. In the host test's dry run a command prints
 * $TG_WIFI_ROOT/dry/<program> when that file exists. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "net_internal.h"
#include "tg_contract.h"

static const char *const DAEMONS[] = { "hostapd", "dnsmasq", "wpa_supplicant" };
#define NDAEMONS (sizeof DAEMONS / sizeof *DAEMONS)

static const volatile sig_atomic_t *g_stop;
static pid_t g_stopped[NDAEMONS];      /* signalled by the last daemons_stop: may still be in /proc */
static size_t g_nstopped;

int net_fail(char *err, size_t n, const char *fmt, ...) {
    if (err && n) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err, n, fmt, ap);
        va_end(ap);
    }
    return -1;
}

static void trim(char *s) {
    size_t l = strlen(s);
    while (l && (s[l - 1] == '\n' || s[l - 1] == '\r' || s[l - 1] == ' ')) s[--l] = 0;
}

/* ---- paths and files ---------------------------------------------------------------------- */

void sys_path(char *out, size_t n, const char *fmt, ...) {
    const char *root = wifi_dry_run() ? getenv("TG_WIFI_ROOT") : NULL;
    int k = snprintf(out, n, "%s", root ? root : "");
    if (k < 0 || (size_t)k >= n) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + k, n - (size_t)k, fmt, ap);
    va_end(ap);
}

void sys_run_path(char *out, size_t n, const char *name) {
    const char *dir = getenv("TG_RUN_DIR");
    if (dir && *dir) snprintf(out, n, "%s/%s", dir, name);
    else sys_path(out, n, "%s/" TG_NETWORK_MOD "/%s", TG_PATH_RUN, name);
}

int sys_read(const char *path, char *buf, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, n - 1);
    int e = errno;
    close(fd);
    errno = e;
    if (r < 0) return -1;
    buf[r] = 0;
    return (int)r;
}

int sys_write(const char *path, mode_t mode, const char *text, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return -1;
    int rc = write(fd, text, len) == (ssize_t)len && fchmod(fd, mode) == 0 ? 0 : -1;
    int e = errno;
    if (close(fd) < 0 && !rc) return -1;
    errno = e;
    return rc;
}

void sys_mkdirs(const char *path, mode_t mode) {
    char b[NET_PATH_MAX];
    snprintf(b, sizeof b, "%s", path);
    for (char *p = b + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(b, mode);
        *p = '/';
    }
    mkdir(b, mode);
}

/* hostapd and wpa_supplicant run as the wifi user: what they read or create must be theirs */
static int give_to_daemon(const char *path) {
    if (wifi_dry_run() || geteuid() != 0) return 0;
    return chown(path, TG_WIFI_DAEMON_UID, TG_WIFI_DAEMON_UID);
}

int sys_write_conf(const char *path, const char *text, int len, int for_daemon, char *err, size_t n) {
    if (len < 0 || len >= NET_CONF_MAX) return net_fail(err, n, "config %s too long", path);
    if (sys_write(path, 0600, text, (size_t)len) < 0) return net_fail(err, n, "cannot write %s: %s", path, strerror(errno));
    if (for_daemon && give_to_daemon(path) < 0)
        return net_fail(err, n, "cannot hand %s to the daemon user: %s", path, strerror(errno));
    return 0;
}

void sys_sockets_dir(char *out, size_t n) {
    sys_path(out, n, "%s", TG_WIFI_SOCKETS_DIR);
    sys_mkdirs(out, 0770);
    if (wifi_dry_run() || geteuid() != 0) return;
    if (give_to_daemon(out) < 0 || chmod(out, 0770) < 0) {}
}

/* ---- time --------------------------------------------------------------------------------- */

long long sys_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

void sys_stop_on(const volatile sig_atomic_t *flag) { g_stop = flag; }

static int stopped(void) { return g_stop && *g_stop; }

int sys_nap(int ms) {
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
    return stopped();
}

/* ---- commands ----------------------------------------------------------------------------- */

static void dry_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void dry_log(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    if (k < 0) return;
    if ((size_t)k > sizeof b - 2) k = (int)sizeof b - 2;
    b[k++] = '\n';
    int fd = open(getenv("TG_WIFI_DRY_RUN"), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return;
    if (write(fd, b, (size_t)k) < 0) {}
    close(fd);
}

static int dry_command(const char *const argv[], char *out, size_t n) {
    char line[768] = "";
    for (int i = 0; argv[i]; i++) {
        size_t l = strlen(line);
        snprintf(line + l, sizeof line - l, "%s%s", i ? " " : "", argv[i]);
    }
    dry_log("%s", line);
    if (out && n) {
        const char *prog = strrchr(argv[0], '/');
        char p[NET_PATH_MAX];
        sys_path(p, sizeof p, "/dry/%s", prog ? prog + 1 : argv[0]);
        if (sys_read(p, out, n) < 0) out[0] = 0;
        trim(out);
    }
    return 0;
}

static int open_output(int capture) {
    if (capture) {
        char p[NET_PATH_MAX];
        sys_run_path(p, sizeof p, "wifi.out");
        int fd = open(p, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) return fd;
    }
    return open("/dev/null", O_RDWR | O_CLOEXEC);
}

static void exec_child(const char *const argv[], int outfd) {
    setpgid(0, 0);
    int nul = open("/dev/null", O_RDONLY);
    if (nul >= 0) dup2(nul, 0);
    dup2(outfd, 1);
    dup2(outfd, 2);
    for (int fd = 3; fd < 1024; fd++) close(fd);
    execv(argv[0], (char *const *)argv);
    dprintf(2, "%s: %s", argv[0], strerror(errno));
    _exit(127);
}

/* its exit status, or a RUN_ value once it was killed (its whole process group) */
static int wait_child(pid_t pid, int ms, int stoppable) {
    long long end = sys_ms() + ms;
    for (;;) {
        int st;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return WIFEXITED(st) ? WEXITSTATUS(st) : RUN_SIGNALED;
        if (r < 0 && errno != EINTR) return RUN_FAILED;
        int why = stoppable && stopped() ? RUN_STOPPED : sys_ms() >= end ? RUN_TIMEOUT : 0;
        if (why) {
            kill(-pid, SIGKILL);
            waitpid(pid, NULL, 0);
            return why;
        }
        usleep(5000);
    }
}

static int run(const char *const argv[], int ms, int stoppable, char *out, size_t n) {
    if (out && n) out[0] = 0;
    if (wifi_dry_run()) return dry_command(argv, out, n);
    int fd = open_output(out && n);
    pid_t pid = fork();
    if (pid < 0) {
        if (fd >= 0) close(fd);
        return RUN_FAILED;
    }
    if (pid == 0) exec_child(argv, fd);
    setpgid(pid, pid);
    int rc = wait_child(pid, ms, stoppable);
    if (out && n && fd >= 0) {
        ssize_t r = pread(fd, out, n - 1, 0);
        out[r > 0 ? r : 0] = 0;
        trim(out);
    }
    if (fd >= 0) close(fd);
    return rc;
}

/* argv (no shell, stdin /dev/null) until it exits or ms passed; with out, its output (stdout and stderr),
 * trimmed. Its exit status, or a RUN_ value. */
int sys_run(const char *const argv[], int ms, char *out, size_t n) { return run(argv, ms, 0, out, n); }

/* the same, and a stop kills it */
int sys_run_stoppable(const char *const argv[], int ms, char *out, size_t n) { return run(argv, ms, 1, out, n); }

/* "<what> failed (<why>)[: <first line of out>]" */
int sys_failed(const char *what, int rc, int ms, const char *out, char *err, size_t n) {
    char why[48];
    if (rc > 0) snprintf(why, sizeof why, "exit %d", rc);
    else if (rc == RUN_TIMEOUT) snprintf(why, sizeof why, "timed out after %d ms", ms);
    else if (rc == RUN_SIGNALED) snprintf(why, sizeof why, "killed by a signal");
    else if (rc == RUN_STOPPED) snprintf(why, sizeof why, "interrupted");
    else snprintf(why, sizeof why, "could not run");
    int line = (int)strcspn(out, "\n");
    return net_fail(err, n, "%s failed (%s)%s%.*s", what, why, line ? ": " : "", line, out);
}

/* a command that has to succeed; its output is kept only for the message */
int sys_step(const char *what, const char *const argv[], int ms, char *err, size_t n) {
    char out[256] = "";
    int rc = sys_run(argv, ms, err ? out : NULL, sizeof out);
    return rc == 0 ? 0 : sys_failed(what, rc, ms, out, err, n);
}

/* ---- processes ---------------------------------------------------------------------------- */

static int comm_is(pid_t pid, const char *comm) {
    char p[NET_PATH_MAX], b[64];
    sys_path(p, sizeof p, "/proc/%d/comm", (int)pid);
    if (sys_read(p, b, sizeof b) < 0) return 0;
    trim(b);
    return !strcmp(b, comm);
}

/* The start time (field 22 of /proc/<pid>/stat, in clock ticks since boot) tells a process from a later one
 * that got its pid. 0 when the process is gone. proc is the /proc directory to read. */
unsigned long long proc_start(const char *proc, pid_t pid) {
    char p[NET_PATH_MAX], b[1024];
    snprintf(p, sizeof p, "%s/%d/stat", proc, (int)pid);
    if (sys_read(p, b, sizeof b) <= 0) return 0;
    /* comm is in parentheses and may hold spaces and parentheses: count from the last ')' */
    char *s = strrchr(b, ')');
    if (!s) return 0;
    s++;
    for (int field = 3; field < 22; field++) {
        s = strchr(s + 1, ' ');
        if (!s) return 0;
    }
    return strtoull(s, NULL, 10);
}

/* Our config path is on its command line; DJI's daemons run from DJI's own files. */
static int cmdline_has(pid_t pid, const char *comm) {
    char p[NET_PATH_MAX], conf[NET_PATH_MAX], name[40], b[1024];
    sys_path(p, sizeof p, "/proc/%d/cmdline", (int)pid);
    int n = sys_read(p, b, sizeof b - 1);
    if (n <= 0) return 0;
    snprintf(name, sizeof name, "%s.conf", comm);
    sys_run_path(conf, sizeof conf, name);
    for (int i = 0; i < n; i++)
        if (!b[i]) b[i] = ' ';
    b[n] = 0;
    return strstr(b, conf) != NULL;
}

/* The process a pidfile records is still the daemon we started: same name, same start time, our config. A
 * pid that someone else (DJI's own hostapd) has since been given is not ours to signal. */
static int alive(pid_t pid, unsigned long long start, const char *comm) {
    char proc[NET_PATH_MAX];
    sys_path(proc, sizeof proc, "/proc");
    return pid > 1 && start && comm_is(pid, comm) && proc_start(proc, pid) == start && cmdline_has(pid, comm) && (wifi_dry_run() || kill(pid, 0) == 0);
}

static int was_stopped(pid_t pid) {
    for (size_t i = 0; i < g_nstopped; i++)
        if (g_stopped[i] == pid) return 1;
    return 0;
}

/* a process named comm, other than the daemons we just stopped; 0 if none */
pid_t proc_find(const char *comm) {
    char p[NET_PATH_MAX];
    sys_path(p, sizeof p, "/proc");
    DIR *d = opendir(p);
    if (!d) return 0;
    pid_t found = 0;
    struct dirent *e;
    while (!found && (e = readdir(d))) {
        char *end;
        long pid = strtol(e->d_name, &end, 10);
        if (e->d_name[0] < '0' || e->d_name[0] > '9' || *end || pid <= 1) continue;
        if (!was_stopped((pid_t)pid) && comm_is((pid_t)pid, comm)) found = (pid_t)pid;
    }
    closedir(d);
    return found;
}

void daemon_pidfile(char *out, size_t n, const char *comm) {
    char name[32];
    snprintf(name, sizeof name, "%s.pid", comm);
    sys_run_path(out, n, name);
}

/* "<pid> <start time>"; the start time is 0 for a pidfile that has none */
static pid_t pidfile_pid(const char *comm, unsigned long long *start) {
    char p[NET_PATH_MAX], b[64];
    daemon_pidfile(p, sizeof p, comm);
    *start = 0;
    if (sys_read(p, b, sizeof b) < 0) return 0;
    char *rest;
    long pid = strtol(b, &rest, 10);
    *start = strtoull(rest, NULL, 10);
    return pid > 1 ? (pid_t)pid : 0;
}

/* the pid of our daemon comm, or 0 when the pidfile names nothing of ours */
static pid_t owned_pid(const char *comm) {
    unsigned long long start;
    pid_t pid = pidfile_pid(comm, &start);
    return alive(pid, start, comm) ? pid : 0;
}

int daemon_alive(const char *comm) { return owned_pid(comm) != 0; }

/* Records the daemon with its start time. hostapd and wpa_supplicant run as the wifi user and cannot write a
 * pidfile in our run dir; dnsmasq writes its own (a bare pid), which this completes. */
void daemon_record(const char *comm) {
    unsigned long long start;
    pid_t pid = pidfile_pid(comm, &start);
    if (!pid || !comm_is(pid, comm)) pid = proc_find(comm);
    if (!pid) return;
    char proc[NET_PATH_MAX], p[NET_PATH_MAX], b[48];
    sys_path(proc, sizeof proc, "/proc");
    daemon_pidfile(p, sizeof p, comm);
    int k = snprintf(b, sizeof b, "%d %llu\n", (int)pid, proc_start(proc, pid));
    sys_write(p, 0644, b, (size_t)k);
}

/* Our daemons, by pidfile: SIGTERM, SIGKILL after ms. A pidfile whose process is not the daemon it recorded
 * (gone, or the pid reused) is removed and its process left alone. Returns how many daemons were ours. */
int daemons_stop(int ms) {
    pid_t pids[NDAEMONS] = { 0 };
    unsigned long long starts[NDAEMONS] = { 0 };
    int ours = 0;
    g_nstopped = 0;
    for (size_t i = 0; i < NDAEMONS; i++) {
        char p[NET_PATH_MAX];
        pid_t pid = pidfile_pid(DAEMONS[i], &starts[i]);
        daemon_pidfile(p, sizeof p, DAEMONS[i]);
        unlink(p);
        if (!alive(pid, starts[i], DAEMONS[i])) continue;
        pids[i] = g_stopped[g_nstopped++] = pid;
        ours++;
        if (wifi_dry_run()) dry_log("kill %s %d", DAEMONS[i], (int)pid);
        else kill(pid, SIGTERM);
    }
    if (wifi_dry_run()) return ours;
    long long end = sys_ms() + ms;
    for (;;) {
        int left = 0;
        for (size_t i = 0; i < NDAEMONS; i++) left += pids[i] && alive(pids[i], starts[i], DAEMONS[i]);
        if (!left || sys_ms() >= end) break;
        usleep(20000);
    }
    int killed = 0;
    for (size_t i = 0; i < NDAEMONS; i++)
        if (pids[i] && alive(pids[i], starts[i], DAEMONS[i])) {
            kill(pids[i], SIGKILL);
            killed = 1;
        }
    if (killed) usleep(100000);
    return ours;
}
