// HTTP through the goggles' own libcurl (BoringSSL, 7.58): loaded with dlopen, since the build
// allows only libc, libdl, libm and liblog as link-time dependencies. TLS is checked against the
// bundle the mod ships, not a system store (the goggles have none): the proxy's certificate chain
// ends in GTS Root R4, and the catalog is only as trustworthy as that check.
// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "mp.h"

typedef void CURL;
typedef int CURLcode;
typedef int CURLoption;

/* libcurl's option numbers (curl/curl.h, stable): the names are not available without the header */
#define OPT_URL 10002
#define OPT_WRITEFUNCTION 20011
#define OPT_WRITEDATA 10001
#define OPT_ERRORBUFFER 10010
#define OPT_FOLLOWLOCATION 52
#define OPT_MAXREDIRS 68
#define OPT_TIMEOUT 13
#define OPT_CONNECTTIMEOUT 78
#define OPT_CAINFO 10065
#define OPT_SSL_VERIFYPEER 64
#define OPT_SSL_VERIFYHOST 81
#define OPT_USERAGENT 10018
#define OPT_FAILONERROR 45
#define OPT_NOSIGNAL 99
#define CURL_ERROR_SIZE 256

typedef struct {
    void *lib;
    CURL *(*init)(void);
    void (*cleanup)(CURL *);
    CURLcode (*setopt)(CURL *, CURLoption, ...);
    CURLcode (*perform)(CURL *);
    const char *(*strerror)(CURLcode);
    CURLcode (*global_init)(long);
} curl_t;

static curl_t g_curl;

static int curl_load(char *err, size_t n) {
    if (g_curl.lib) return 0;
    const char *names[] = { "libcurl.so", "libcurl.so.4", NULL };
    for (int i = 0; names[i] && !g_curl.lib; i++) g_curl.lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
    if (!g_curl.lib) { snprintf(err, n, "no libcurl on the goggles: %s", dlerror()); return -1; }
    g_curl.init = (CURL *(*)(void))dlsym(g_curl.lib, "curl_easy_init");
    g_curl.cleanup = (void (*)(CURL *))dlsym(g_curl.lib, "curl_easy_cleanup");
    g_curl.setopt = (CURLcode (*)(CURL *, CURLoption, ...))dlsym(g_curl.lib, "curl_easy_setopt");
    g_curl.perform = (CURLcode (*)(CURL *))dlsym(g_curl.lib, "curl_easy_perform");
    g_curl.strerror = (const char *(*)(CURLcode))dlsym(g_curl.lib, "curl_easy_strerror");
    g_curl.global_init = (CURLcode (*)(long))dlsym(g_curl.lib, "curl_global_init");
    if (!g_curl.init || !g_curl.cleanup || !g_curl.setopt || !g_curl.perform || !g_curl.global_init) {
        snprintf(err, n, "libcurl lacks the symbols this mod uses");
        return -1;
    }
    /* 3 = CURL_GLOBAL_ALL: SSL and the Windows socket layer; harmless elsewhere */
    if (g_curl.global_init(3) != 0) { snprintf(err, n, "curl_global_init failed"); return -1; }
    return 0;
}

typedef struct {
    char *data;
    size_t len, cap;
    int fd;
    size_t limit;
    int too_big;
    int failed;
} sink_t;

static size_t write_cb(char *p, size_t size, size_t nmemb, void *user) {
    sink_t *s = user;
    size_t k = size * nmemb;
    if (s->failed) return 0;
    if (k > s->limit - s->len) { s->too_big = 1; return 0; }
    if (s->fd >= 0) {
        for (size_t off = 0; off < k;) {
            ssize_t w = write(s->fd, p + off, k - off);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { s->failed = 1; return 0; }
            off += (size_t)w;
        }
        s->len += k;
        return k;
    }
    if (s->len + k + 1 > s->cap) {
        size_t cap = s->cap ? s->cap : 65536;
        while (cap < s->len + k + 1) cap *= 2;
        char *nb = realloc(s->data, cap);
        if (!nb) { s->failed = 1; return 0; }
        s->data = nb;
        s->cap = cap;
    }
    memcpy(s->data + s->len, p, k);
    s->len += k;
    s->data[s->len] = 0;
    return k;
}

/* One GET. body_path set: into that file; else into a malloc'd string. */
static int get(const char *url, const char *ca, const char *body_path, char **body, size_t *len, size_t limit,
               char *err, size_t n) {
    if (curl_load(err, n) < 0) return -1;
    sink_t s = { .fd = -1, .limit = limit };
    if (body_path) {
        s.fd = open(body_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (s.fd < 0) { snprintf(err, n, "cannot write %s: %s", body_path, strerror(errno)); return -1; }
    }
    CURL *c = g_curl.init();
    if (!c) {
        if (s.fd >= 0) { close(s.fd); unlink(body_path); }
        snprintf(err, n, "cannot start a request");
        return -1;
    }
    char eb[CURL_ERROR_SIZE] = "";
    g_curl.setopt(c, OPT_URL, url);
    g_curl.setopt(c, OPT_CAINFO, ca);
    g_curl.setopt(c, OPT_SSL_VERIFYPEER, 1L);
    g_curl.setopt(c, OPT_SSL_VERIFYHOST, 2L);
    g_curl.setopt(c, OPT_FOLLOWLOCATION, 1L);
    g_curl.setopt(c, OPT_MAXREDIRS, 5L);
    g_curl.setopt(c, OPT_CONNECTTIMEOUT, (long)TG_PROXY_TIMEOUT_S);
    g_curl.setopt(c, OPT_TIMEOUT, (long)TG_PROXY_TIMEOUT_S);
    g_curl.setopt(c, OPT_USERAGENT, TG_PROXY_USER_AGENT);
    g_curl.setopt(c, OPT_FAILONERROR, 1L);
    g_curl.setopt(c, OPT_NOSIGNAL, 1L);
    g_curl.setopt(c, OPT_ERRORBUFFER, eb);
    g_curl.setopt(c, OPT_WRITEFUNCTION, write_cb);
    g_curl.setopt(c, OPT_WRITEDATA, &s);
    CURLcode rc = g_curl.perform(c);
    g_curl.cleanup(c);
    if (s.fd >= 0 && close(s.fd) < 0) s.failed = 1;
    if (rc != 0 || s.failed || s.too_big) {
        const char *why = s.too_big ? "the answer is larger than this mod accepts"
                          : s.failed ? "writing the answer failed"
                          : eb[0] ? eb : g_curl.strerror ? g_curl.strerror(rc) : "the request failed";
        snprintf(err, n, "%s", why);
        if (body_path) unlink(body_path);
        free(s.data);
        return -1;
    }
    if (body_path) return 0;
    if (!s.data) {
        s.data = calloc(1, 1);
        if (!s.data) { snprintf(err, n, "out of memory"); return -1; }
    }
    if (body) *body = s.data;
    else free(s.data);
    if (len) *len = s.len;
    return 0;
}

/* The listing: 4 MiB is far past the proxy's whole catalog; a hostile or broken answer is cut off. */
#define LISTING_MAX (4 * 1024 * 1024)

int mp_http_get(const char *url, const char *ca, char **body, size_t *len, char *err, size_t n) {
    return get(url, ca, NULL, body, len, LISTING_MAX, err, n);
}

/* A mod archive: at most what the plan allows one to be. */
int mp_http_get_file(const char *url, const char *ca, const char *path, char *err, size_t n) {
    return get(url, ca, path, NULL, NULL, (size_t)TG_INSTALL_MAX_ARCHIVE_BYTES, err, n);
}

void mp_http_free(char *body) { free(body); }

/* ---- zip: busybox's unzip, the only one on the goggles -------------------------------------- */

#define UNZIP TG_ZIP_UNZIP

/* A test points TG_ZIP_UNZIP at a host unzip through the environment: on the goggles it is busybox,
 * which takes the applet's name as its first argument; a plain unzip does not. */
static const char *unzip_path(int *applet) {
#ifdef TG_HOST
    const char *p = getenv("TG_ZIP_UNZIP");
    if (p && *p) { *applet = 0; return p; }
#endif
    *applet = 1;
    return TG_ZIP_UNZIP;
}

/* busybox unzip writes what the archive says, so its size is the archive's own claim, not the plan's
 * (release.json is checked afterwards, and only the files it lists stay). The limit comes from the
 * mod's contract: an archive that unpacks past it is refused and the directory removed. */
int mp_zip_extract(const char *zip, const char *dir, char *err, size_t n) {
    if (mp_mkdirs(dir, 0755) < 0) { snprintf(err, n, "cannot create %s: %s", dir, strerror(errno)); return -1; }
    pid_t pid = fork();
    if (pid < 0) { snprintf(err, n, "fork: %s", strerror(errno)); return -1; }
    if (pid == 0) {
        int nul = open("/dev/null", O_WRONLY);
        if (nul >= 0) { dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }
        int applet = 1;
        const char *path = unzip_path(&applet);
        if (applet) execl(path, "busybox", "unzip", "-o", "-q", zip, "-d", dir, (char *)NULL);
        else execl(path, path, "-o", "-q", zip, "-d", dir, (char *)NULL);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    {
        long long total = 0;
        if (mp_tree_bytes(dir, &total) == 0 && total > (long long)TG_INSTALL_MAX_UNPACKED_BYTES) {
            mp_rm_rf(dir);
            snprintf(err, n, "the archive unpacks past %lld MB", (long long)TG_INSTALL_MAX_UNPACKED_BYTES / (1024 * 1024));
            return -1;
        }
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        snprintf(err, n, "the archive could not be unpacked");
        return -1;
    }
    return 0;
}
