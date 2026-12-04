// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * screencap.c — fetch GUI-plane screenshots from core.display.
 *
 * Two paths. The shared-memory path (preferred) connects to an abstract Unix
 * socket core.display opens at init, receives a memfd via SCM_RIGHTS, mmaps
 * it, and reads each frame straight out of RAM (no filesystem round-trips).
 * The file path (fallback) writes a scale to TG_PATH_RUN "/display/screencap.req"
 * and core.display replies with BGRA in TG_PATH_RUN "/display/screencap.bgra"
 * — simpler but bottlenecked by ext4 writes on the goggles' /data partition.
 *
 * This file loads no DJI library.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "bridge.h"
#include "tg_contract.h"

#define REQ_FILE  TG_PATH_RUN "/display/screencap.req"
#define CAP_FILE  TG_PATH_RUN "/display/screencap.bgra"
#define CAP_ERR   TG_PATH_RUN "/display/screencap.bgra.err"

/* Keep this exactly in sync with device/core/display/display.c. Filesystem path
 * (not abstract) so the socket inherits the run-dir SELinux label that both
 * dji_services (the bridge) and dji_glasses (core.display) can use. */
#define SHM_SOCK_PATH TG_PATH_RUN "/display/screencap.sock"
#define SHM_FRAME_MAX ((size_t)1920 * 1080 * 4u)

static int g_scale = 2;
static int g_w = TG_SCREEN_W / 2;
static int g_h = TG_SCREEN_H / 2;

/* Shared-memory session state. shm_fd is -1 when we haven't connected or have
 * fallen back to the file path. */
static int   shm_sock = -1;
static int   shm_memfd = -1;
static void *shm_map = NULL;
static int   shm_tried = 0;   /* 1 once we've attempted the socket connect */

/* ---- shared-memory path --------------------------------------------------- */

static int recvmsg_with_fd(int s, void *body, size_t body_len, int *fd_out) {
    struct iovec iov = { .iov_base = body, .iov_len = body_len };
    struct msghdr m = {0};
    char cbuf[CMSG_SPACE(sizeof(int))];
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = cbuf;
    m.msg_controllen = sizeof cbuf;
    ssize_t r;
    do { r = recvmsg(s, &m, 0); } while (r < 0 && errno == EINTR);
    if (r <= 0) return -1;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            memcpy(fd_out, CMSG_DATA(c), sizeof(int));
            return (int)r;
        }
    }
    return -1;
}

static int shm_try_connect(void) {
    shm_tried = 1;
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) { vlog("screencap-shm: socket: %s", strerror(errno)); return -1; }
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    strncpy(addr.sun_path, SHM_SOCK_PATH, sizeof addr.sun_path - 1);
    if (connect(s, (struct sockaddr *)&addr, sizeof addr) < 0) {
        vlog("screencap-shm: connect %s: %s (falling back to file path)", SHM_SOCK_PATH, strerror(errno));
        close(s);
        return -1;
    }
    uint32_t hello[2] = {0, 0};
    int fd = -1;
    if (recvmsg_with_fd(s, hello, sizeof hello, &fd) < 0 || fd < 0) {
        vlog("screencap-shm: no memfd in greeting (falling back to file path)");
        close(s);
        return -1;
    }
    void *m = mmap(NULL, SHM_FRAME_MAX, PROT_READ, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) {
        vlog("screencap-shm: mmap: %s (falling back to file path)", strerror(errno));
        close(fd); close(s);
        return -1;
    }
    shm_sock = s;
    shm_memfd = fd;
    shm_map = m;
    vlog("screencap-shm: connected (max=%ux%u)", hello[0], hello[1]);
    return 0;
}

static void shm_disconnect(void) {
    if (shm_map) { munmap(shm_map, SHM_FRAME_MAX); shm_map = NULL; }
    if (shm_memfd >= 0) { close(shm_memfd); shm_memfd = -1; }
    if (shm_sock >= 0) { close(shm_sock); shm_sock = -1; }
}

static int shm_fetch(shot_t *out) {
    if (shm_sock < 0) return -1;
    uint32_t req = (uint32_t)g_scale;
    ssize_t n;
    do { n = send(shm_sock, &req, sizeof req, 0); } while (n < 0 && errno == EINTR);
    if (n < 0) { vlog("screencap-shm: send: %s", strerror(errno)); shm_disconnect(); return -1; }
    uint32_t reply[4];
    do { n = recv(shm_sock, reply, sizeof reply, 0); } while (n < 0 && errno == EINTR);
    if (n < (ssize_t)sizeof reply) { vlog("screencap-shm: recv short"); shm_disconnect(); return -1; }
    if (reply[0] != 0) { vlog("screencap-shm: refused (status=%u)", reply[0]); return -EAGAIN; }
    uint32_t w = reply[1], h = reply[2], bytes = reply[3];
    if (bytes > SHM_FRAME_MAX) { vlog("screencap-shm: bogus bytes=%u", bytes); shm_disconnect(); return -EIO; }
    if (out->cap < bytes) {
        uint8_t *p = realloc(out->bgra, bytes);
        if (!p) return -ENOMEM;
        out->bgra = p;
        out->cap = bytes;
    }
    memcpy(out->bgra, shm_map, bytes);
    out->w = (int)w;
    out->h = (int)h;
    out->scale = g_scale;
    out->pts_us = now_us();
    return 0;
}

/* ---- file path (fallback) ------------------------------------------------- */

static int write_scale_file(int scale) {
    int fd = open(REQ_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    char d[4];
    int n = snprintf(d, sizeof d, "%d\n", scale);
    int rc = write(fd, d, (size_t)n) == n ? 0 : -1;
    close(fd);
    return rc;
}

static int read_all(int fd, uint8_t *buf, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t r = read(fd, buf + off, n - off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    return 0;
}

static int file_fetch(shot_t *out, int timeout_ms) {
    size_t need = (size_t)g_w * (size_t)g_h * 4u;
    if (out->cap < need) {
        uint8_t *p = realloc(out->bgra, need);
        if (!p) return -ENOMEM;
        out->bgra = p;
        out->cap = need;
    }
    out->w = g_w;
    out->h = g_h;
    out->scale = g_scale;

    if (access(CAP_FILE, F_OK) != 0 && access(CAP_ERR, F_OK) != 0) {
        if (write_scale_file(g_scale) < 0) {
            vlog("screencap: cannot write %s: %s", REQ_FILE, strerror(errno));
            return -errno;
        }
    }

    struct timespec sleep_ts = { 0, 2 * 1000 * 1000 };
    uint64_t deadline = now_us() + (uint64_t)timeout_ms * 1000u;
    for (;;) {
        struct stat st;
        if (stat(CAP_FILE, &st) == 0 && (size_t)st.st_size == need) break;
        if (access(CAP_ERR, F_OK) == 0) {
            char reason[256] = "";
            int fd = open(CAP_ERR, O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                ssize_t n = read(fd, reason, sizeof reason - 1);
                if (n > 0) reason[n] = 0;
                close(fd);
            }
            unlink(CAP_ERR);
            vlog("screencap: refused: %s", reason);
            return -EAGAIN;
        }
        if (now_us() > deadline) {
            vlog("screencap: no reply within %d ms (session running?)", timeout_ms);
            return -ETIMEDOUT;
        }
        nanosleep(&sleep_ts, NULL);
    }

    int fd = open(CAP_FILE, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { vlog("screencap: open %s: %s", CAP_FILE, strerror(errno)); return -errno; }
    int rc = read_all(fd, out->bgra, need);
    close(fd);
    unlink(CAP_FILE);
    if (rc < 0) { vlog("screencap: short read of %s", CAP_FILE); return -EIO; }
    out->pts_us = now_us();

    (void)write_scale_file(g_scale);  /* pipeline next */
    return 0;
}

/* ---- public ---------------------------------------------------------------- */

int screencap_init(int scale) {
    if (scale != 1 && scale != 2 && scale != 4) {
        vlog("screencap: scale %d not in {1,2,4}; using 2", scale);
        scale = 2;
    }
    g_scale = scale;
    g_w = TG_SCREEN_W / scale;
    g_h = TG_SCREEN_H / scale;
    /* Prime the file-path leftovers from an earlier session. */
    unlink(CAP_FILE);
    unlink(CAP_ERR);
    unlink(REQ_FILE);
    vlog("screencap: %dx%d (scale=%d)", g_w, g_h, scale);
    return 0;
}

int screencap_fetch(shot_t *out, int timeout_ms) {
    /* Try the shared-memory path on the first call; fall back permanently to
     * the file path if the socket isn't there (older core.display builds). */
    if (!shm_tried) shm_try_connect();
    if (shm_sock >= 0) {
        int rc = shm_fetch(out);
        if (rc >= 0 || rc == -EAGAIN) return rc;
        /* Connection dropped mid-session: fall back to file for this frame. */
    }
    return file_fetch(out, timeout_ms);
}

void screencap_free(shot_t *s) {
    free(s->bgra);
    s->bgra = NULL;
    s->cap = 0;
    shm_disconnect();
}
