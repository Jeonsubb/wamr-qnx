/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * wasmrm - a QNX resource manager whose device logic is a WebAssembly module.
 *
 *   wasmrm [-v] [-t MS] [-p PRIO] [--dir=DIR]... /dev/wasm/NAME MODULE
 *
 * The host side (this file) owns the pathname, the message loop and the
 * client replies. The guest only sees a byte buffer inside its own linear
 * memory. Two kinds of guest failure are contained:
 *
 *   - a trap (out-of-bounds access, unreachable, stack exhaustion, ...):
 *     the client gets EIO;
 *   - a call that does not return within the deadline (-t, default 1000 ms):
 *     a QNX timer delivers a pulse to a watchdog thread, which stops the
 *     guest; the client gets ETIMEDOUT.
 *
 * In both cases the instance is thrown away and a fresh one is started; the
 * pathname and every open file descriptor survive. SIGHUP reloads the module
 * file, so the logic can be replaced while clients keep their descriptors
 * open. PATH.info is a read-only text node with the host's counters.
 *
 * Guest ABI: see guest/wasm_resmgr.h and docs/RESMGR.md.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>
#include <sys/neutrino.h>

#include "wasm_export.h"

#define GUEST_STACK_SIZE (64 * 1024)
#define GUEST_HEAP_SIZE (64 * 1024)

#define DEFAULT_DEADLINE_MS 1000
#define DEFAULT_WATCHDOG_PRIO 64
#define WD_PULSE_EXPIRED (_PULSE_CODE_MINAVAIL + 1)
#define WD_PULSE_QUIT (_PULSE_CODE_MINAVAIL + 2)
#define EXIT_GUEST_STUCK 3
/* guest_call() results that are not a guest return value */
#define CALL_TRAPPED INT32_MIN
#define CALL_TIMED_OUT (INT32_MIN + 1)

struct guest {
    const char *file;
    uint8_t *image;
    wasm_module_t module;
    wasm_module_inst_t inst;
    wasm_exec_env_t env;
    wasm_function_inst_t fn_read;
    wasm_function_inst_t fn_write;
    uint32_t buf_addr; /* address of the I/O buffer in guest memory */
    uint32_t buf_size;
    uint32_t image_size;
    bool is_aot;
    unsigned long calls, traps, timeouts, starts, loads, restores;
    char last_fault[128];
    /* Optional guest state that survives a restart (rm_state exports) */
    uint32_t state_addr, state_size, state_id;
    uint8_t *saved; /* copy taken after the last call that returned */
    uint32_t saved_size, saved_cap, saved_id;
    unsigned faults_in_row;
};

/* Largest state object a guest may declare */
#define MAX_STATE_SIZE 65536u
/* After this many faults with no good call in between, the saved state is
   suspected of causing them and is dropped */
#define MAX_FAULTS_IN_ROW 3

/*
 * Deadline for guest calls.
 *
 * The request thread arms a one-shot timer before it enters the guest and
 * disarms it afterwards. When the timer expires the kernel sends a pulse to
 * the watchdog thread, which asks the runtime to stop the instance: the
 * interpreter (and AOT code compiled with wamrc --enable-multi-thread) polls
 * that request at every loop back-edge and call, so the guest call returns
 * with an exception. wamrc only emits the checks for a module with a shared
 * memory. If the guest is still running one more deadline later (AOT code
 * without those checks, or a blocking host call), the process exits, which
 * releases the blocked clients with an error instead of leaving them
 * reply-blocked for ever.
 *
 * Why a separate thread at a fixed high priority: a resource manager thread
 * runs at the priority of the client it is serving, so a spinning guest
 * spins at the client's priority. The watchdog has to outrank it to get the
 * CPU on a single core.
 */
struct watchdog {
    unsigned deadline_ms; /* 0 = no deadline */
    int prio;
    int chid, coid;
    timer_t timer;
    pthread_t thread;
    pthread_mutex_t lock;
    /* protected by lock */
    bool armed;
    bool stop_sent;
    uint64_t due_ns;
    wasm_module_inst_t inst;
};

static struct guest guest;
static struct watchdog wd = { .deadline_ms = DEFAULT_DEADLINE_MS,
                              .prio = DEFAULT_WATCHDOG_PRIO,
                              .lock = PTHREAD_MUTEX_INITIALIZER };
static const char *wasi_dirs[8];
static uint32_t wasi_dir_count;
static int verbose;
static volatile sig_atomic_t want_reload;
static volatile sig_atomic_t want_exit;
static int sig_coid = -1; /* connection to the dispatch channel */
static int sig_pulse_code;

/* One write() per line, so messages stay whole next to a shell prompt */
static void
logmsg(const char *fmt, ...)
{
    char line[256];
    int n = snprintf(line, sizeof(line), "wasmrm: ");
    va_list ap;

    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 2)
        n = (int)sizeof(line) - 2;
    line[n++] = '\n';
    if (write(STDERR_FILENO, line, (size_t)n) < 0) {
        /* nothing useful to do when stderr is gone */
    }
}

static uint8_t *
read_file(const char *path, uint32_t *size)
{
    struct stat st;
    uint8_t *buf;
    FILE *f = fopen(path, "rb");

    if (!f)
        return NULL;
    if (fstat(fileno(f), &st) != 0 || st.st_size <= 0
        || !(buf = malloc((size_t)st.st_size))) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)st.st_size, f) != (size_t)st.st_size) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size = (uint32_t)st.st_size;
    return buf;
}

static uint64_t
now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

/*
 * Caller holds wd.lock. ms == 0 disarms. The expiry is an absolute time that
 * is stored before the timer is armed, so the watchdog never sees a pulse
 * for this expiry while the clock is still short of due_ns.
 */
static void
wd_set_timer(unsigned ms)
{
    struct itimerspec its;

    memset(&its, 0, sizeof(its));
    if (ms) {
        wd.due_ns = now_ns() + (uint64_t)ms * 1000000u;
        its.it_value.tv_sec = (time_t)(wd.due_ns / 1000000000u);
        its.it_value.tv_nsec = (long)(wd.due_ns % 1000000000u);
    }
    if (timer_settime(wd.timer, TIMER_ABSTIME, &its, NULL) == -1)
        logmsg("timer_settime: %s", strerror(errno));
}

static void
wd_arm(wasm_module_inst_t inst)
{
    if (!wd.deadline_ms)
        return;
    pthread_mutex_lock(&wd.lock);
    wd.inst = inst;
    wd.stop_sent = false;
    wd.armed = true;
    wd_set_timer(wd.deadline_ms);
    pthread_mutex_unlock(&wd.lock);
}

/* Returns true if the watchdog stopped the call that just returned. */
static bool
wd_disarm(void)
{
    bool stopped;

    if (!wd.deadline_ms)
        return false;
    pthread_mutex_lock(&wd.lock);
    wd_set_timer(0);
    wd.armed = false;
    wd.inst = NULL;
    stopped = wd.stop_sent;
    pthread_mutex_unlock(&wd.lock);
    return stopped;
}

static void *
wd_main(void *arg)
{
    struct _pulse pulse;

    (void)arg;
    for (;;) {
        if (MsgReceivePulse(wd.chid, &pulse, sizeof(pulse), NULL) == -1) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pulse.code == WD_PULSE_QUIT)
            break;
        if (pulse.code != WD_PULSE_EXPIRED)
            continue;

        pthread_mutex_lock(&wd.lock);
        /*
         * A pulse can be left over from a call that returned just as its
         * timer fired. The time check tells it apart from a real expiry of
         * the call that is running now.
         */
        if (wd.armed && now_ns() >= wd.due_ns) {
            if (!wd.stop_sent) {
                wd.stop_sent = true;
                wasm_runtime_terminate(wd.inst);
                wd_set_timer(wd.deadline_ms); /* second chance, then exit */
            }
            else {
                logmsg("guest did not stop %u ms after the deadline (AOT "
                       "code without stop checks, see docs/RESMGR.md, or a "
                       "blocking host call); exiting to release clients",
                       wd.deadline_ms);
                _exit(EXIT_GUEST_STUCK);
            }
        }
        pthread_mutex_unlock(&wd.lock);
    }
    return NULL;
}

static bool
wd_start(void)
{
    struct sigevent ev;
    pthread_attr_t attr;
    struct sched_param sp;
    sigset_t all, old;
    int rc;

    if (!wd.deadline_ms)
        return true;
    /* Private, fixed priority: receiving a pulse must not change it */
    wd.chid = ChannelCreate(_NTO_CHF_PRIVATE | _NTO_CHF_FIXED_PRIORITY);
    if (wd.chid == -1) {
        logmsg("ChannelCreate: %s", strerror(errno));
        return false;
    }
    wd.coid = ConnectAttach(0, 0, wd.chid, _NTO_SIDE_CHANNEL, 0);
    if (wd.coid == -1) {
        logmsg("ConnectAttach: %s", strerror(errno));
        return false;
    }
    SIGEV_PULSE_INIT(&ev, wd.coid, wd.prio, WD_PULSE_EXPIRED, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &wd.timer) == -1) {
        logmsg("timer_create: %s", strerror(errno));
        return false;
    }

    pthread_attr_init(&attr);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    sp.sched_priority = wd.prio;
    pthread_attr_setschedparam(&attr, &sp);
    /* Signals (SIGHUP, SIGTERM) belong to the message loop thread */
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);
    rc = pthread_create(&wd.thread, &attr, wd_main, NULL);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        logmsg("cannot start the watchdog thread at priority %d: %s",
               wd.prio, strerror(rc));
        return false;
    }
    return true;
}

static void
wd_stop(void)
{
    if (!wd.deadline_ms)
        return;
    MsgSendPulse(wd.coid, wd.prio, WD_PULSE_QUIT, 0);
    pthread_join(wd.thread, NULL);
    timer_delete(wd.timer);
    ConnectDetach(wd.coid);
    ChannelDestroy(wd.chid);
}

/* The runtime's description of why the last call failed */
static const char *
guest_exception(struct guest *g)
{
    const char *text = g->inst ? wasm_runtime_get_exception(g->inst) : NULL;

    return text ? text : "call failed without an exception";
}

static void
guest_stop(struct guest *g)
{
    if (g->env)
        wasm_runtime_destroy_exec_env(g->env);
    if (g->inst)
        wasm_runtime_deinstantiate(g->inst);
    g->env = NULL;
    g->inst = NULL;
}

static bool
call_i32(struct guest *g, const char *name, uint32_t *out)
{
    wasm_val_t res = { .kind = WASM_I32 };
    wasm_function_inst_t fn = wasm_runtime_lookup_function(g->inst, name);
    bool ok, stopped;

    if (!fn) {
        logmsg("%s: missing export '%s'", g->file, name);
        return false;
    }
    wd_arm(g->inst); /* start-up calls run guest code too */
    ok = wasm_runtime_call_wasm_a(g->env, fn, 1, &res, 0, NULL);
    stopped = wd_disarm();
    if (stopped) {
        logmsg("%s: %s() did not return within %u ms", g->file, name,
               wd.deadline_ms);
        return false;
    }
    if (!ok) {
        logmsg("%s: %s() failed: %s", g->file, name, guest_exception(g));
        return false;
    }
    *out = (uint32_t)res.of.i32;
    return true;
}

/* Create a fresh instance of the loaded module. */
static bool
guest_start(struct guest *g)
{
    char err[160];

    g->state_size = 0;
    g->inst = wasm_runtime_instantiate(g->module, GUEST_STACK_SIZE,
                                       GUEST_HEAP_SIZE, err, sizeof(err));
    if (!g->inst) {
        logmsg("%s: instantiate failed: %s", g->file, err);
        return false;
    }
    g->env = wasm_runtime_create_exec_env(g->inst, GUEST_STACK_SIZE);
    if (!g->env) {
        logmsg("%s: cannot create exec env", g->file);
        goto fail;
    }
    g->fn_read = wasm_runtime_lookup_function(g->inst, "rm_read");
    g->fn_write = wasm_runtime_lookup_function(g->inst, "rm_write");
    if (!g->fn_read && !g->fn_write) {
        logmsg("%s: exports neither rm_read nor rm_write", g->file);
        goto fail;
    }
    if (!call_i32(g, "rm_buf", &g->buf_addr)
        || !call_i32(g, "rm_buf_size", &g->buf_size))
        goto fail;
    if (g->buf_size == 0
        || !wasm_runtime_validate_app_addr(g->inst, g->buf_addr,
                                           g->buf_size)) {
        logmsg("%s: rm_buf()/rm_buf_size() is not inside guest memory",
               g->file);
        goto fail;
    }
    if (wasm_runtime_lookup_function(g->inst, "rm_state")) {
        if (!call_i32(g, "rm_state", &g->state_addr)
            || !call_i32(g, "rm_state_size", &g->state_size)
            || !call_i32(g, "rm_state_id", &g->state_id))
            goto fail;
        if (g->state_size == 0 || g->state_size > MAX_STATE_SIZE
            || !wasm_runtime_validate_app_addr(g->inst, g->state_addr,
                                               g->state_size)) {
            logmsg("%s: rm_state()/rm_state_size() is not a valid object of "
                   "at most %u bytes", g->file, MAX_STATE_SIZE);
            goto fail;
        }
    }
    g->starts++;
    return true;
fail:
    guest_stop(g);
    return false;
}

/* Keep a copy of the guest's state object. Called after a call returned. */
static void
state_save(struct guest *g)
{
    if (!g->state_size
        || !wasm_runtime_validate_app_addr(g->inst, g->state_addr,
                                           g->state_size))
        return;
    if (g->saved_cap < g->state_size) {
        uint8_t *p = realloc(g->saved, g->state_size);
        if (!p) {
            /* better no copy than one older than the last good call */
            g->saved_size = 0;
            logmsg("cannot keep guest state: out of memory");
            return;
        }
        g->saved = p;
        g->saved_cap = g->state_size;
    }
    memcpy(g->saved, wasm_runtime_addr_app_to_native(g->inst, g->state_addr),
           g->state_size);
    g->saved_size = g->state_size;
    g->saved_id = g->state_id;
}

/*
 * Put the saved copy into the current instance. The instance must declare
 * the same id and an object at least as large: a newer module may append
 * fields, which then keep their initial values.
 */
static bool
state_restore(struct guest *g)
{
    if (!g->saved_size || !g->state_size || g->saved_id != g->state_id
        || g->saved_size > g->state_size
        || !wasm_runtime_validate_app_addr(g->inst, g->state_addr,
                                           g->state_size))
        return false;
    memcpy(wasm_runtime_addr_app_to_native(g->inst, g->state_addr), g->saved,
           g->saved_size);
    g->restores++;
    return true;
}

/* (Re)load the module file. The old module stays in place if this fails. */
static bool
guest_load(struct guest *g)
{
    char err[160];
    uint32_t size = 0;
    uint8_t *image = read_file(g->file, &size);
    wasm_module_t module;
    struct guest old = *g;

    if (!image) {
        logmsg("cannot read %s: %s", g->file, strerror(errno));
        return false;
    }
    module = wasm_runtime_load(image, size, err, sizeof(err));
    if (!module) {
        logmsg("%s: load failed: %s", g->file, err);
        free(image);
        return false;
    }
    /* The guest gets the directories named with --dir and the standard
       descriptors (see main), nothing else */
    wasm_runtime_set_wasi_args(module, wasi_dirs, wasi_dir_count, NULL, 0,
                               NULL, 0, NULL, 0);

    g->image = image;
    g->module = module;
    g->inst = NULL;
    g->env = NULL;
    if (!guest_start(g)) {
        wasm_runtime_unload(module);
        free(image);
        *g = old;
        return false;
    }
    if (old.module) {
        guest_stop(&old);
        wasm_runtime_unload(old.module);
        free(old.image);
    }
    g->loads++;
    g->image_size = size;
    g->is_aot =
        wasm_runtime_get_file_package_type(image, size) == Wasm_Module_AoT;
    logmsg("loaded %s (%u bytes, %s), I/O buffer %u bytes", g->file, size,
           g->is_aot ? "AOT" : "bytecode", g->buf_size);
    g->faults_in_row = 0;
    if (g->saved_size) {
        if (state_restore(g))
            logmsg("state carried over to the new module (%u bytes)",
                   g->saved_size);
        else {
            logmsg("saved state not carried over (id 0x%x, %u bytes): the "
                   "new module starts empty", g->saved_id, g->saved_size);
            g->saved_size = 0;
        }
    }
    return true;
}

/*
 * Call rm_read/rm_write under the deadline. Returns the guest's result
 * (>= 0 bytes, < 0 -errno), or CALL_TRAPPED / CALL_TIMED_OUT, in which case
 * the instance has been replaced.
 */
static int32_t
guest_call(struct guest *g, wasm_function_inst_t fn, const char *name,
           int64_t offset, uint32_t len)
{
    wasm_val_t res = { .kind = WASM_I32 };
    wasm_val_t args[2] = { { .kind = WASM_I64, .of.i64 = offset },
                           { .kind = WASM_I32, .of.i32 = (int32_t)len } };
    bool ok, stopped;

    g->calls++;
    wd_arm(g->inst);
    ok = wasm_runtime_call_wasm_a(g->env, fn, 1, &res, 2, args);
    stopped = wd_disarm();
    if (ok && !stopped) {
        g->faults_in_row = 0;
        state_save(g);
        return res.of.i32;
    }

    /*
     * A stopped instance is not reused even if the call got to its end in
     * the same instant: the stop request stays set in it.
     */
    if (stopped) {
        g->timeouts++;
        snprintf(g->last_fault, sizeof(g->last_fault),
                 "%s: no return within %u ms", name, wd.deadline_ms);
        logmsg("guest missed the %u ms deadline in %s(), stopped",
               wd.deadline_ms, name);
    }
    else {
        g->traps++;
        snprintf(g->last_fault, sizeof(g->last_fault), "%s: %s", name,
                 guest_exception(g));
        logmsg("guest trapped in %s(): %s", name, guest_exception(g));
    }
    guest_stop(g);
    if (guest_start(g)) {
        logmsg("guest restarted (fault #%lu), device stays up",
               g->traps + g->timeouts);
        if (g->saved_size && ++g->faults_in_row >= MAX_FAULTS_IN_ROW) {
            g->saved_size = 0;
            logmsg("%d faults in a row: saved state dropped, guest starts "
                   "empty", MAX_FAULTS_IN_ROW);
        }
        else if (state_restore(g))
            logmsg("state of the last good call put back (%u bytes)",
                   g->saved_size);
    }
    else
        logmsg("guest could not be restarted; requests fail with EIO "
               "until SIGHUP");
    return stopped ? CALL_TIMED_OUT : CALL_TRAPPED;
}

/*
 * The guest returns -errno with its own libc's numbers, which for wasi-libc
 * are the WASI ones (EINVAL is 28 there, and 28 is ENOSPC on QNX). Translate
 * the ones a device can sensibly report; anything else becomes EIO.
 */
static int
guest_errno(int32_t wasi_errno)
{
    switch (wasi_errno) {
        case 2: return EACCES;
        case 6: return EAGAIN;
        case 8: return EBADF;
        case 10: return EBUSY;
        case 18: return EDOM;
        case 22: return EFBIG;
        case 28: return EINVAL;
        case 29: return EIO;
        case 35: return EMSGSIZE;
        case 43: return ENODEV;
        case 44: return ENOENT;
        case 48: return ENOMEM;
        case 51: return ENOSPC;
        case 52: return ENOSYS;
        case 58: return ENOTSUP;
        case 59: return ENOTTY;
        case 60: return ENXIO;
        case 61: return EOVERFLOW;
        case 63: return EPERM;
        case 64: return EPIPE;
        case 68: return ERANGE;
        case 69: return EROFS;
        case 70: return ESPIPE;
        case 73: return ETIMEDOUT;
        default: return EIO;
    }
}

static uint8_t *
guest_buf(struct guest *g)
{
    /* Look the address up on every call: memory.grow may move the memory */
    if (!wasm_runtime_validate_app_addr(g->inst, g->buf_addr, g->buf_size))
        return NULL;
    return wasm_runtime_addr_app_to_native(g->inst, g->buf_addr);
}

static int
io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    struct guest *g = &guest;
    uint8_t *buf;
    uint32_t max;
    int32_t n;
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);

    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    if (!g->inst)
        return EIO;
    if (!g->fn_read)
        return ENOTSUP;

    max = _IO_READ_GET_NBYTES(msg) < g->buf_size
              ? (uint32_t)_IO_READ_GET_NBYTES(msg)
              : g->buf_size;
    n = guest_call(g, g->fn_read, "rm_read", ocb->offset, max);
    if (n == CALL_TRAPPED)
        return EIO;
    if (n == CALL_TIMED_OUT)
        return ETIMEDOUT;
    if (n < 0)
        return guest_errno(-n);
    if ((uint32_t)n > max || !(buf = guest_buf(g))) {
        logmsg("rm_read() returned %d for a %u byte request", n, max);
        return EIO;
    }

    ocb->offset += n;
    if (n > 0)
        ocb->attr->flags |= IOFUNC_ATTR_ATIME;
    _IO_SET_READ_NBYTES(ctp, n);
    if (n == 0)
        return _RESMGR_NPARTS(0);
    /* Reply straight out of guest memory; the kernel copies it to the client */
    SETIOV(ctp->iov, buf, n);
    return _RESMGR_NPARTS(1);
}

static int
io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    struct guest *g = &guest;
    uint8_t *buf;
    size_t len;
    ssize_t got;
    int32_t n;
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);

    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    if (!g->inst)
        return EIO;
    if (!g->fn_write)
        return ENOTSUP;

    len = _IO_WRITE_GET_NBYTES(msg);
    if (len > g->buf_size)
        len = g->buf_size; /* short write, the client sends the rest again */
    if (!(buf = guest_buf(g)))
        return EIO;
    /* Copy the client's data directly into the guest's buffer */
    got = resmgr_msgget(ctp, buf, len, sizeof(msg->i));
    if (got < 0)
        return errno;

    n = guest_call(g, g->fn_write, "rm_write", ocb->offset, (uint32_t)got);
    if (n == CALL_TRAPPED)
        return EIO;
    if (n == CALL_TIMED_OUT)
        return ETIMEDOUT;
    if (n < 0)
        return guest_errno(-n);
    if (n > got)
        n = (int32_t)got;

    ocb->offset += n;
    if (n > 0)
        ocb->attr->flags |= IOFUNC_ATTR_MTIME | IOFUNC_ATTR_CTIME;
    _IO_SET_WRITE_NBYTES(ctp, n);
    return _RESMGR_NPARTS(0);
}

/*
 * PATH.info: the host's view of the device, as text. No guest involved.
 * There is one snapshot for all readers, taken when a read starts at offset
 * 0, so two programs reading it at the same moment share that snapshot.
 */
static int
info_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    static char text[640];
    static int len;
    struct guest *g = &guest;
    int n;
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);

    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;

    /* One snapshot per pass over the file, like the guests do */
    if (ocb->offset == 0 || len == 0) {
        len = snprintf(text, sizeof(text),
                       "module     %s (%s, %u bytes)\n"
                       "state      %s\n"
                       "buffer     %u bytes\n"
                       "deadline   %u ms\n"
                       "calls      %lu\n"
                       "traps      %lu\n"
                       "timeouts   %lu\n"
                       "instances  %lu\n"
                       "loads      %lu\n"
                       "restores   %lu\n"
                       "last_fault %s\n",
                       g->file, g->is_aot ? "AOT" : "bytecode", g->image_size,
                       g->inst ? "running" : "failed", g->buf_size,
                       wd.deadline_ms, g->calls, g->traps, g->timeouts,
                       g->starts, g->loads, g->restores,
                       g->last_fault[0] ? g->last_fault : "none");
        if (len > (int)sizeof(text) - 1)
            len = (int)sizeof(text) - 1;
    }

    n = ocb->offset < len ? len - (int)ocb->offset : 0;
    if ((size_t)n > _IO_READ_GET_NBYTES(msg))
        n = (int)_IO_READ_GET_NBYTES(msg);
    _IO_SET_READ_NBYTES(ctp, n);
    if (n == 0)
        return _RESMGR_NPARTS(0);
    SETIOV(ctp->iov, text + ocb->offset, n);
    ocb->offset += n;
    return _RESMGR_NPARTS(1);
}

/*
 * A signal sets a flag and sends a pulse to the dispatch channel. The pulse
 * is what wakes the message loop: relying on EINTR alone would miss a signal
 * that arrives while the loop is not inside dispatch_block().
 */
static void
on_signal(int signo)
{
    int saved_errno = errno;

    if (signo == SIGHUP)
        want_reload = 1;
    else
        want_exit = 1;
    if (sig_coid != -1)
        MsgSendPulse(sig_coid, -1, sig_pulse_code, signo);
    errno = saved_errno;
}

static int
on_signal_pulse(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp;
    (void)code;
    (void)flags;
    (void)handle;
    return 0; /* the loop in main() looks at the flags */
}

static int
usage(void)
{
    fputs("usage: wasmrm [-v] [-t MS] [-p PRIO] [-m MODE] [-u UID:GID] "
          "[--dir=DIR]... /dev/wasm/NAME MODULE\n"
          "  MODULE   WebAssembly module (.wasm bytecode or .aot from wamrc)\n"
          "  -t MS    deadline for one guest call in milliseconds (default "
          "1000, 0 = none)\n"
          "  -p PRIO  priority of the watchdog thread (default 64); must be "
          "above the\n"
          "           priority of every client\n"
          "  -m MODE  permissions of the device, octal (default 0666)\n"
          "  -u UID:GID owner of the device (default: the user running "
          "wasmrm)\n"
          "  --dir=   directory the guest may open through WASI (default: "
          "none)\n"
          "  -v       print the counters on exit\n"
          "The counters are also readable at any time from "
          "/dev/wasm/NAME.info\n"
          "signals: SIGHUP reloads MODULE, SIGTERM/SIGINT detach and exit\n",
          stderr);
    return 2;
}

int
main(int argc, char **argv)
{
    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs, info_funcs;
    static iofunc_attr_t attr, info_attr;
    static char info_path[PATH_MAX];
    resmgr_attr_t rattr;
    dispatch_t *dpp;
    dispatch_context_t *ctp;
    struct sigaction sa;
    const char *path = NULL;
    char *end;
    unsigned long dev_mode = 0666;
    long dev_uid = -1, dev_gid = -1;
    int i, id, info_id;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v"))
            verbose = 1;
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) {
            unsigned long ms = strtoul(argv[++i], &end, 10);

            if (*end || end == argv[i] || ms > 3600000)
                return usage();
            wd.deadline_ms = (unsigned)ms;
        }
        else if (!strcmp(argv[i], "-p") && i + 1 < argc) {
            long prio = strtol(argv[++i], &end, 10);

            if (*end || end == argv[i] || prio < 1 || prio > 255)
                return usage();
            wd.prio = (int)prio;
        }
        else if (!strcmp(argv[i], "-m") && i + 1 < argc) {
            dev_mode = strtoul(argv[++i], &end, 8);
            if (*end || end == argv[i] || dev_mode > 0777)
                return usage();
        }
        else if (!strcmp(argv[i], "-u") && i + 1 < argc) {
            dev_uid = strtol(argv[++i], &end, 10);
            if (end == argv[i] || *end != ':' || dev_uid < 0)
                return usage();
            dev_gid = strtol(end + 1, &end, 10);
            if (*end || dev_gid < 0)
                return usage();
        }
        else if (!strncmp(argv[i], "--dir=", 6) && wasi_dir_count < 8)
            wasi_dirs[wasi_dir_count++] = argv[i] + 6;
        else if (argv[i][0] == '-')
            return usage();
        else if (!path)
            path = argv[i];
        else if (!guest.file)
            guest.file = argv[i];
        else
            return usage();
    }
    if (!path || !guest.file)
        return usage();

    /*
     * A WASI guest inherits the host's standard descriptors. Its stdout and
     * stderr are useful as a debug log; its stdin is pointed at /dev/null so
     * that a guest cannot block the device by reading from a terminal. A
     * closed log pipe must not end the host either.
     */
    i = open("/dev/null", O_RDONLY);
    if (i == -1 || dup2(i, STDIN_FILENO) == -1)
        logmsg("cannot redirect stdin: %s", strerror(errno));
    if (i > STDIN_FILENO)
        close(i);
    signal(SIGPIPE, SIG_IGN);

    if (!wasm_runtime_init()) {
        logmsg("cannot initialise the WebAssembly runtime");
        return 1;
    }
    if (!wd_start() || !guest_load(&guest))
        return 1;

    dpp = dispatch_create();
    if (!dpp) {
        logmsg("dispatch_create: %s", strerror(errno));
        return 1;
    }
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 4096;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS,
                     &io_funcs);
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    iofunc_attr_init(&attr, S_IFCHR | (mode_t)dev_mode, NULL, NULL);
    if (dev_uid >= 0) {
        attr.uid = (uid_t)dev_uid;
        attr.gid = (gid_t)dev_gid;
    }

    id = resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, 0, &connect_funcs,
                       &io_funcs, &attr);
    if (id == -1) {
        logmsg("resmgr_attach(%s): %s", path, strerror(errno));
        return 1;
    }

    /* Second pathname, same message loop: the host's counters as text */
    memcpy(&info_funcs, &io_funcs, sizeof(info_funcs));
    info_funcs.read = info_read;
    info_funcs.write = NULL;
    iofunc_attr_init(&info_attr, S_IFREG | 0444, NULL, NULL);
    snprintf(info_path, sizeof(info_path), "%s.info", path);
    info_id = resmgr_attach(dpp, &rattr, info_path, _FTYPE_ANY, 0,
                            &connect_funcs, &info_funcs, &info_attr);
    if (info_id == -1) {
        logmsg("resmgr_attach(%s): %s", info_path, strerror(errno));
        return 1;
    }

    sig_pulse_code =
        pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_signal_pulse, NULL);
    sig_coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    if (sig_pulse_code == -1 || sig_coid == -1) {
        logmsg("cannot set up the signal pulse: %s", strerror(errno));
        return 1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    ctp = dispatch_context_alloc(dpp);
    if (!ctp) {
        logmsg("dispatch_context_alloc: %s", strerror(errno));
        return 1;
    }
    if (wd.deadline_ms)
        logmsg("serving %s (pid %d), deadline %u ms per guest call", path,
               (int)getpid(), wd.deadline_ms);
    else
        logmsg("serving %s (pid %d), no deadline", path, (int)getpid());

    while (!want_exit) {
        dispatch_context_t *got = dispatch_block(ctp);

        if (got)
            dispatch_handler(got);
        else if (errno != EINTR)
            logmsg("dispatch_block: %s", strerror(errno));

        if (want_reload) {
            want_reload = 0;
            if (!guest_load(&guest))
                logmsg("reload failed, keeping the running module");
        }
    }

    resmgr_detach(dpp, info_id, _RESMGR_DETACH_ALL);
    resmgr_detach(dpp, id, _RESMGR_DETACH_ALL);
    wd_stop();
    if (verbose)
        logmsg("exit: %lu guest calls, %lu traps, %lu timeouts, %lu "
               "instances, %lu loads",
               guest.calls, guest.traps, guest.timeouts, guest.starts,
               guest.loads);
    guest_stop(&guest);
    wasm_runtime_unload(guest.module);
    free(guest.image);
    free(guest.saved);
    wasm_runtime_destroy();
    return 0;
}
