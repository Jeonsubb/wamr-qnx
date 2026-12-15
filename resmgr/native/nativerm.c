/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * nativerm: the comparison case for wasmrm. It is an ordinary single-threaded
 * QNX resource manager with the GPS parser of guest/gps_v1.c compiled into
 * it as native code, bugs included. Nothing stands between the parser and
 * the process: when the parser loops, the one request thread loops and every
 * client stays blocked; when it writes through a bad index, the process
 * dies and the descriptors its clients hold are dead.
 *
 *   nativerm /dev/native/gps &
 *
 * It exists for the side by side demo (tools/devmon.c) and is not meant to
 * be used for anything else.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>

/* Build the guest as plain functions in this file */
#define RM_EXPORT(name) name
#include "../guest/gps_v1.c"

static int
io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    size_t want;
    int32_t n;
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);

    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    want = _IO_READ_GET_NBYTES(msg);
    if (want > RM_BUF_SIZE)
        want = RM_BUF_SIZE;
    n = rm_read(ocb->offset, (int32_t)want);
    if (n < 0)
        return -n;
    _IO_SET_READ_NBYTES(ctp, n);
    if (n == 0)
        return _RESMGR_NPARTS(0);
    SETIOV(ctp->iov, rm_io, n);
    ocb->offset += n;
    return _RESMGR_NPARTS(1);
}

static int
io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    size_t len;
    ssize_t got;
    int32_t n;
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);

    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    len = _IO_WRITE_GET_NBYTES(msg);
    if (len > RM_BUF_SIZE)
        len = RM_BUF_SIZE;
    got = resmgr_msgget(ctp, rm_io, len, sizeof(msg->i));
    if (got < 0)
        return errno;
    n = rm_write(ocb->offset, (int32_t)got);
    if (n < 0)
        return -n;
    ocb->offset += n;
    _IO_SET_WRITE_NBYTES(ctp, n);
    return _RESMGR_NPARTS(0);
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

    if (argc != 2) {
        fprintf(stderr, "usage: nativerm PATH\n");
        return 2;
    }
    dpp = dispatch_create();
    if (!dpp) {
        perror("nativerm: dispatch_create");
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
    if (resmgr_attach(dpp, &rattr, argv[1], _FTYPE_ANY, 0, &connect_funcs,
                      &io_funcs, &attr) == -1) {
        perror("nativerm: resmgr_attach");
        return 1;
    }
    fprintf(stderr, "nativerm: serving %s (pid %d), parser is native code\n",
            argv[1], (int)getpid());
    ctp = dispatch_context_alloc(dpp);
    if (!ctp) {
        perror("nativerm: dispatch_context_alloc");
        return 1;
    }
    for (;;) {
        dispatch_context_t *got = dispatch_block(ctp);
        if (got)
            dispatch_handler(got);
    }
}
