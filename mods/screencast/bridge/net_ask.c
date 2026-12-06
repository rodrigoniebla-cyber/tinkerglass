// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "net_ask.h"
#include "tg_contract.h"

#define ASK_MS 40000
#define STOP_GRACE_MS 6000
#define OUT_MAX 2048

extern char **environ;

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

int conf_value(const char *text, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    for (const char *l = text; *l;) {
        if (!strncmp(l, key, kl) && l[kl] == '=') {
            size_t len = strcspn(l + kl + 1, "\r\n");
            if (len >= n) len = n - 1;
            memcpy(out, l + kl + 1, len);
            out[len] = 0;
            return 1;
        }
        const char *nl = strchr(l, '\n');
        if (!nl) break;
        l = nl + 1;
    }
    return 0;
}

/* ours, with the network mod's run dir and config instead of Screen Cast's */
static char **child_env(void) {
    static char mod[] = "TG_MOD_ID=" TG_NETWORK_MOD;
    static char run[400], cfg[400];
    const char *root = getenv("TG_RUN_ROOT"), *cf = getenv("TG_CONFIG_FILE");
    snprintf(run, sizeof run, "TG_RUN_DIR=%s/" TG_NETWORK_MOD, root && *root ? root : TG_PATH_RUN);
    if (cf && *cf && strrchr(cf, '/')) snprintf(cfg, sizeof cfg, "TG_CONFIG_FILE=%.*s/" TG_NETWORK_MOD ".conf", (int)(strrchr(cf, '/') - cf), cf);
    else snprintf(cfg, sizeof cfg, "TG_CONFIG_FILE=%s/" TG_NETWORK_MOD ".conf", TG_PATH_CONFIG);
    int n = 0;
    while (environ[n]) n++;
    char **env = calloc((size_t)n + 4, sizeof *env);
    if (!env) return NULL;
    int k = 0;
    for (int i = 0; i < n; i++)
        if (strncmp(environ[i], "TG_RUN_DIR=", 11) && strncmp(environ[i], "TG_CONFIG_FILE=", 15) && strncmp(environ[i], "TG_MOD_ID=", 10))
            env[k++] = environ[i];
    env[k++] = mod;
    env[k++] = run;
    env[k++] = cfg;
    return env;
}

/* stdout and stderr (whose lines start with "network: ") in out; the exit status, or -1 */
static int ask(const char *arg, const volatile sig_atomic_t *stop, char *out, size_t n) {
    const char *bin = getenv("TG_NETWORK_BIN");
    char path[320];
    snprintf(path, sizeof path, "%s", bin && *bin ? bin : TG_PATH_CURRENT "/" TG_NETWORK_BIN);
    out[0] = 0;
    char **env = child_env();
    int pfd[2];
    if (!env || pipe2(pfd, O_CLOEXEC) < 0) {
        free(env);
        return -1;
    }
    char *argv[] = { path, (char *)arg, NULL };
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        free(env);
        return -1;
    }
    if (pid == 0) {
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) dup2(nul, 0);
        dup2(pfd[1], 1);
        dup2(pfd[1], 2);
        execve(path, argv, env);
        dprintf(2, "network: cannot run %s: %s\n", path, strerror(errno));
        _exit(127);
    }
    free(env);
    close(pfd[1]);
    size_t len = 0;
    int termed = 0, status = 0;
    long long end = now_ms() + ASK_MS, killat = 0;
    for (;;) {
        struct pollfd pf = { pfd[0], POLLIN, 0 };
        int r = poll(&pf, 1, 100);
        if (r > 0 && (pf.revents & (POLLIN | POLLHUP))) {
            ssize_t got = read(pfd[0], out + len, n - 1 - len);
            if (got > 0) len += (size_t)got;
            else if (got == 0) break;
        }
        long long t = now_ms();
        if (!termed && ((stop && *stop) || t >= end)) {
            kill(pid, SIGTERM);
            termed = 1;
            killat = t + STOP_GRACE_MS;
        }
        if (termed && t >= killat) {
            kill(pid, SIGKILL);
            break;
        }
    }
    close(pfd[0]);
    out[len] = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int net_wanted(void) {
    char out[OUT_MAX], v[32];
    if (ask("status", NULL, out, sizeof out) != 0) return 0;
    if (conf_value(out, "state", v, sizeof v) && strcmp(v, "down")) return 1;
    return conf_value(out, "configured", v, sizeof v) && strcmp(v, "off");
}

int net_ask_up(const volatile sig_atomic_t *stop, net_link_t *link, char *err, size_t n) {
    char out[OUT_MAX], v[64];
    memset(link, 0, sizeof *link);
    int rc = ask("up", stop, out, sizeof out);
    if (rc != 0) {
        const char *w = strstr(out, "network: ");
        snprintf(err, n, "%.*s", w ? (int)strcspn(w + 9, "\r\n") : 0, w ? w + 9 : "");
        if (!err[0]) snprintf(err, n, "the network program failed (exit %d)", rc);
        return -1;
    }
    conf_value(out, "interface", link->ifname, sizeof link->ifname);
    conf_value(out, "address", link->ip, sizeof link->ip);
    conf_value(out, "link", link->link, sizeof link->link);
    conf_value(out, "mode", link->mode, sizeof link->mode);
    link->changed = conf_value(out, "changed", v, sizeof v) && !strcmp(v, "1");
    if (!link->ip[0]) {
        snprintf(err, n, "the network program reported no address");
        return -1;
    }
    return 0;
}

void net_ask_down(void) {
    char out[OUT_MAX];
    ask("down", NULL, out, sizeof out);
}
