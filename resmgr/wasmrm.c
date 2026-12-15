/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * wasmrm - a QNX resource manager whose device logic is a WebAssembly module.
 *
 *   wasmrm [-v] [--dir=DIR] /dev/wasm/NAME module.wasm|module.aot
 *
 * The host side (this file) owns the pathname, the message loop and the
 * client replies. The guest only sees a byte buffer inside its own linear
 * memory. If the guest traps (out-of-bounds access, unreachable, stack
 * exhaustion, ...) the client gets EIO, the instance is thrown away and a
 * fresh one is started; the pathname and every open file descriptor survive.
 * SIGHUP reloads the module file, so the logic can be replaced while clients
 * keep their descriptors open.
 *
 * Guest ABI: see guest/wasm_resmgr.h and docs/RESMGR.md.
 */
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>
#include <sys/neutrino.h>

#include "wasm_export.h"

#define GUEST_STACK_SIZE (64 * 1024)
#define GUEST_HEAP_SIZE (64 * 1024)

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
    unsigned long calls, traps, starts, loads;
};

static struct guest guest;
static const char *wasi_dirs[8];
static uint32_t wasi_dir_count;
static int verbose;
static volatile sig_atomic_t want_reload;
static volatile sig_atomic_t want_exit;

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

    if (!fn) {
        logmsg("%s: missing export '%s'", g->file, name);
        return false;
    }
    if (!wasm_runtime_call_wasm_a(g->env, fn, 1, &res, 0, NULL)) {
        logmsg("%s: %s() failed: %s", g->file, name,
               wasm_runtime_get_exception(g->inst));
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
    g->starts++;
    return true;
fail:
    guest_stop(g);
    return false;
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
    /* The guest gets stdio and the directories named with --dir, nothing else */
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
    logmsg("loaded %s (%u bytes, %s), I/O buffer %u bytes", g->file, size,
           wasm_runtime_get_file_package_type(image, size)
                   == Wasm_Module_AoT
               ? "AOT"
               : "bytecode",
           g->buf_size);
    return true;
}

/*
 * Call rm_read/rm_write. Returns the guest's result (>= 0 bytes, < 0 -errno),
 * or INT32_MIN after a trap, in which case the instance has been replaced.
 */
static int32_t
guest_call(struct guest *g, wasm_function_inst_t fn, const char *name,
           int64_t offset, uint32_t len)
{
    wasm_val_t res = { .kind = WASM_I32 };
    wasm_val_t args[2] = { { .kind = WASM_I64, .of.i64 = offset },
                           { .kind = WASM_I32, .of.i32 = (int32_t)len } };

    g->calls++;
    if (wasm_runtime_call_wasm_a(g->env, fn, 1, &res, 2, args))
        return res.of.i32;

    g->traps++;
    logmsg("guest trapped in %s(): %s", name,
           wasm_runtime_get_exception(g->inst));
    guest_stop(g);
    if (guest_start(g))
        logmsg("guest restarted (trap #%lu), device stays up", g->traps);
    else
        logmsg("guest could not be restarted; requests fail with EIO "
               "until SIGHUP");
    return INT32_MIN;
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

    max = msg->i.nbytes < g->buf_size ? (uint32_t)msg->i.nbytes : g->buf_size;
    n = guest_call(g, g->fn_read, "rm_read", ocb->offset, max);
    if (n == INT32_MIN)
        return EIO;
    if (n < 0)
        return -n;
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
    if (n == INT32_MIN)
        return EIO;
    if (n < 0)
        return -n;
    if (n > got)
        n = (int32_t)got;

    ocb->offset += n;
    if (n > 0)
        ocb->attr->flags |= IOFUNC_ATTR_MTIME | IOFUNC_ATTR_CTIME;
    _IO_SET_WRITE_NBYTES(ctp, n);
    return _RESMGR_NPARTS(0);
}

static void
on_signal(int signo)
{
    if (signo == SIGHUP)
        want_reload = 1;
    else
        want_exit = 1;
}

static int
usage(void)
{
    fputs("usage: wasmrm [-v] [--dir=DIR]... /dev/wasm/NAME MODULE\n"
          "  MODULE   WebAssembly module (.wasm bytecode or .aot from wamrc)\n"
          "  --dir=   directory the guest may open through WASI (default: "
          "none)\n"
          "  -v       log every restart and reload\n"
          "signals: SIGHUP reloads MODULE, SIGTERM/SIGINT detach and exit\n",
          stderr);
    return 2;
}

int
main(int argc, char **argv)
{
    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    static iofunc_attr_t attr;
    resmgr_attr_t rattr;
    dispatch_t *dpp;
    dispatch_context_t *ctp;
    struct sigaction sa;
    const char *path = NULL;
    int i, id;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v"))
            verbose = 1;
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

    if (!wasm_runtime_init()) {
        logmsg("cannot initialise the WebAssembly runtime");
        return 1;
    }
    if (!guest_load(&guest))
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
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    id = resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, 0, &connect_funcs,
                       &io_funcs, &attr);
    if (id == -1) {
        logmsg("resmgr_attach(%s): %s", path, strerror(errno));
        return 1;
    }

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal; /* no SA_RESTART: wake the message loop */
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    ctp = dispatch_context_alloc(dpp);
    if (!ctp) {
        logmsg("dispatch_context_alloc: %s", strerror(errno));
        return 1;
    }
    logmsg("serving %s (pid %d)", path, (int)getpid());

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

    resmgr_detach(dpp, id, _RESMGR_DETACH_ALL);
    if (verbose)
        logmsg("exit: %lu guest calls, %lu traps, %lu instances, %lu loads",
               guest.calls, guest.traps, guest.starts, guest.loads);
    guest_stop(&guest);
    wasm_runtime_unload(guest.module);
    free(guest.image);
    wasm_runtime_destroy();
    return 0;
}
