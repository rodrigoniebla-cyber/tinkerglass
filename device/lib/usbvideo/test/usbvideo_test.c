// SPDX-License-Identifier: AGPL-3.0-or-later
/* The USB pump with FIFOs standing in for the FunctionFS endpoint files: bytes cross in both
 * directions, a session ends when the stream breaks, and the interface can be opened again.
 * The interface lock: one program at a time, a second one learns who has it, and a holder
 * that dies gives it back. */
#include <assert.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define TG_USB_FFS_DIR "/tmp/tg-usbvideo-test"
#define TG_USBVIDEO_LOCK TG_USB_FFS_DIR "/video.lock"
#include "../usbvideo.c"

void vlog(const char *fmt, ...) { (void)fmt; }

static void read_exact(int fd, void *buf, size_t n) {
    uint8_t *p = buf;
    struct pollfd pf = { .fd = fd, .events = POLLIN };
    while (n) {
        assert(poll(&pf, 1, 3000) == 1);
        ssize_t r = read(fd, p, n);
        assert(r > 0);
        p += r;
        n -= (size_t)r;
    }
}

static void lock_tests(void) {
    char holder[64], want[64];
    assert(bulk_open("screencast", holder, sizeof holder) >= 0);
    snprintf(want, sizeof want, "screencast (pid %d)", (int)getpid());

    /* another program (its own open file description of the lock) */
    pid_t p = fork();
    if (p == 0) {
        g_lock = -1;
        int r = lock_take("pcdisplay", holder, sizeof holder);
        _exit(r == -1 && errno == EBUSY && !strcmp(holder, want) ? 0 : 1);
    }
    int st;
    assert(waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    bulk_close();

    /* free again; a holder that dies without closing gives it back */
    p = fork();
    if (p == 0) {
        g_lock = -1;
        _exit(lock_take("pcdisplay", NULL, 0) == 0 ? 0 : 1);   /* exits holding it */
    }
    assert(waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    assert(lock_take("screencast", holder, sizeof holder) == 0);
    lock_release();

    /* busy: bulk_open fails before it touches the endpoints, and names the holder */
    int ready[2];
    assert(pipe(ready) == 0);
    p = fork();
    if (p == 0) {
        g_lock = -1;
        lock_take("pcdisplay", NULL, 0);
        (void)!write(ready[1], "x", 1);
        pause();
        _exit(0);
    }
    char c;
    assert(read(ready[0], &c, 1) == 1);
    errno = 0;
    assert(bulk_open("screencast", holder, sizeof holder) == -1 && errno == EBUSY);
    snprintf(want, sizeof want, "pcdisplay (pid %d)", (int)p);
    assert(!strcmp(holder, want));
    assert(g_ep_out < 0 && g_ep_in < 0 && g_lock < 0);
    kill(p, SIGKILL);
    assert(waitpid(p, &st, 0) == p);
    assert(bulk_open("screencast", holder, sizeof holder) >= 0);
    bulk_close();
}

int main(void) {
    (void)!system("rm -rf " TG_USB_FFS_DIR);
    assert(mkdir(TG_USB_FFS_DIR, 0700) == 0);
    assert(!bulk_ready());
    assert(mkfifo(EP_OUT, 0600) == 0 && mkfifo(EP_IN, 0600) == 0);
    assert(bulk_ready());

    /* the "host" ends, opened first so that the bridge's opens don't block */
    int host_out = open(EP_OUT, O_RDWR | O_NONBLOCK);     /* host to goggles: we write */
    int host_in = open(EP_IN, O_RDWR | O_NONBLOCK);       /* goggles to host: we read */
    assert(host_out >= 0 && host_in >= 0);

    for (int round = 0; round < 3; round++) {             /* a session, then the interface again */
        int fd = bulk_open("pcdisplay", NULL, 0);
        assert(fd >= 0);
        assert(bulk_open("pcdisplay", NULL, 0) == fd);    /* idempotent while open */

        uint8_t rec[300];
        for (size_t i = 0; i < sizeof rec; i++) rec[i] = (uint8_t)(i + round);
        assert(write(host_out, rec, sizeof rec) == (ssize_t)sizeof rec);
        uint8_t got[sizeof rec];
        read_exact(fd, got, sizeof got);
        assert(!memcmp(rec, got, sizeof rec));

        for (size_t i = 0; i < sizeof rec; i++) rec[i] = (uint8_t)(255 - i - round);
        assert(write(fd, rec, sizeof rec) == (ssize_t)sizeof rec);
        read_exact(host_in, got, sizeof got);
        assert(!memcmp(rec, got, sizeof rec));

        if (round == 1) {                                 /* the endpoint breaks: the session ends */
            shutdown(g_pump_fd, SHUT_RDWR);
            struct pollfd pf = { .fd = fd, .events = POLLIN };
            assert(poll(&pf, 1, 3000) == 1);
            char c;
            assert(recv(fd, &c, 1, 0) == 0);              /* EOF, not a hang */
        }
        bulk_close();                                     /* joins the pumps blocked in the endpoints */
    }
    bulk_close();                                         /* closing twice is fine */
    lock_tests();
    (void)!system("rm -rf " TG_USB_FFS_DIR);
    puts("usb video interface ok");
    return 0;
}
