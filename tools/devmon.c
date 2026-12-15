/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * devmon: watch devices the way a client sees them. For every path it opens
 * the device ONCE, then reads it a few times per second on that same
 * descriptor, and draws one status row and one history bar per device in
 * the top lines of the terminal. The shell keeps the lines below.
 *
 *   devmon /dev/native/gps /dev/wasm/gps &
 *   ...
 *   slay devmon
 *
 * Status:
 *   UP        the last read was answered
 *   NO REPLY  a read has been waiting for the server for more than half a
 *             second (the server is stuck; the client is blocked with it)
 *   DEAD FD   the read failed: the server went away and this descriptor is
 *             no longer usable, also not after the server is started again
 *
 * It never reopens a device. That is the point: it shows what a client that
 * was already connected goes through.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>

#define MAX_DEV 4
#define MAX_HIST 256
#define TICK_MS 200
#define STUCK_MS 500

struct dev {
    const char *path;
    int fd;
    pthread_mutex_t lock;
    char text[160];      /* last answer */
    int err;             /* errno of the last read, 0 if it was answered */
    uint64_t busy_since; /* start of the read in progress, 0 if none */
    uint64_t opened;
    char hist[MAX_HIST]; /* 'u' up, 'n' no reply, 'd' dead, 0 no sample */
};

static struct dev devs[MAX_DEV];
static int ndev;
static int cols = 100, rows = 30;
static volatile sig_atomic_t stop;

static uint64_t
now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void
nap(unsigned ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void *
reader(void *arg)
{
    struct dev *d = arg;
    char buf[160];

    for (;;) {
        ssize_t n;

        pthread_mutex_lock(&d->lock);
        d->busy_since = now_ms();
        pthread_mutex_unlock(&d->lock);

        n = lseek(d->fd, 0, SEEK_SET) == -1 ? -1
                                             : read(d->fd, buf, sizeof(buf) - 1);

        pthread_mutex_lock(&d->lock);
        d->busy_since = 0;
        if (n > 0) {
            buf[n] = '\0';
            buf[strcspn(buf, "\n")] = '\0';
            snprintf(d->text, sizeof(d->text), "%s", buf);
            d->err = 0;
        }
        else
            d->err = n < 0 ? errno : EIO;
        pthread_mutex_unlock(&d->lock);
        nap(150);
    }
    return NULL;
}

static void
on_signal(int signo)
{
    (void)signo;
    stop = 1;
}

/* Append to the frame; everything is written with one write() per tick so
   that it does not mix with what the shell prints. */
static char frame[16384];
static size_t flen;

static void
put(const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(frame + flen, sizeof(frame) - flen, fmt, ap);
    va_end(ap);
    if (n > 0 && flen + (size_t)n < sizeof(frame))
        flen += (size_t)n;
}

static void
draw(void)
{
    uint64_t now = now_ms();
    int hist_len = cols - 2 < MAX_HIST ? cols - 2 : MAX_HIST;
    int i, k;

    flen = 0;
    put("\0337"); /* save the shell's cursor */
    for (i = 0; i < ndev; i++) {
        struct dev *d = &devs[i];
        char badge[64], text[160];
        char state;
        int used;

        pthread_mutex_lock(&d->lock);
        if (d->busy_since && now - d->busy_since > STUCK_MS) {
            state = 'n';
            snprintf(badge, sizeof(badge),
                     "\033[1;97;41m NO REPLY %5.1f s \033[0m",
                     (double)(now - d->busy_since) / 1000);
        }
        else if (d->err) {
            state = 'd';
            snprintf(badge, sizeof(badge),
                     "\033[1;97;41m DEAD FD: %.14s \033[0m", strerror(d->err));
        }
        else {
            state = 'u';
            snprintf(badge, sizeof(badge), "\033[1;30;42m   UP   \033[0m");
        }
        snprintf(text, sizeof(text), "%s", d->text);
        pthread_mutex_unlock(&d->lock);

        memmove(d->hist, d->hist + 1, (size_t)hist_len - 1);
        d->hist[hist_len - 1] = state;

        /* status row */
        put("\033[%d;1H\033[0m\033[K", 1 + i * 2);
        used = 1 + (int)strlen(d->path) + 2 + 8 + 2;
        put(" \033[1m%s\033[0m  %s  ", d->path, badge);
        if (state != 'u')
            used += 12;
        put("%.*s", cols - used - 1 > 0 ? cols - used - 1 : 0,
            state == 'u' ? text : "(this client opened the device once)");
        /* history bar */
        put("\033[%d;1H\033[0m\033[K ", 2 + i * 2);
        for (k = 0; k < hist_len; k++) {
            switch (d->hist[k]) {
                case 'u': put("\033[48;5;34m "); break;
                case 'n':
                case 'd': put("\033[48;5;160m "); break;
                default: put("\033[48;5;236m "); break;
            }
        }
        put("\033[0m");
    }
    put("\033[%d;1H\033[0m\033[K\033[2m", 1 + ndev * 2);
    for (k = 0; k < cols; k++)
        put("-");
    put("\033[0m\0338"); /* back to the shell's cursor */
    if (write(STDOUT_FILENO, frame, flen) < 0)
        stop = 1;
}

int
main(int argc, char **argv)
{
    struct winsize ws;
    struct sigaction sa;
    char buf[64];
    int i, n, top;

    if (argc < 2 || argc > 1 + MAX_DEV) {
        fprintf(stderr, "usage: devmon PATH [PATH...]   (up to %d)\n", MAX_DEV);
        return 2;
    }
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
    for (i = 1; i < argc; i++) {
        struct dev *d = &devs[ndev];
        pthread_t t;

        d->path = argv[i];
        d->fd = open(d->path, O_RDONLY);
        if (d->fd == -1) {
            fprintf(stderr, "devmon: %s: %s\n", d->path, strerror(errno));
            return 1;
        }
        d->opened = now_ms();
        pthread_mutex_init(&d->lock, NULL);
        if (pthread_create(&t, NULL, reader, d) != 0) {
            fprintf(stderr, "devmon: cannot start a thread\n");
            return 1;
        }
        ndev++;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    /* Clear, give the shell the lines below the panel, park the cursor */
    top = 2 + ndev * 2;
    n = snprintf(buf, sizeof(buf), "\033[2J\033[%d;%dr\033[%d;1H", top, rows,
                 top);
    if (write(STDOUT_FILENO, buf, (size_t)n) < 0)
        return 1;
    while (!stop) {
        draw();
        nap(TICK_MS);
    }
    n = snprintf(buf, sizeof(buf), "\033[r\033[2J\033[H");
    if (write(STDOUT_FILENO, buf, (size_t)n) < 0)
        return 1;
    return 0;
}
