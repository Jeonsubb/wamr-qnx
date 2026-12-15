/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * Guest side of wasmrm. Include this in one C file, define RM_BUF_SIZE if
 * 4096 is not what you want, and implement rm_read() and/or rm_write().
 *
 *   int32_t rm_read(int64_t offset, int32_t max);
 *       Put up to max bytes for file position offset into rm_io and return
 *       how many (0 = end of file), or a negative errno.
 *
 *   int32_t rm_write(int64_t offset, int32_t len);
 *       rm_io holds len bytes written by the client. Return how many were
 *       consumed, or a negative errno.
 *
 * A negative errno is the guest libc's own value (-EINVAL from <errno.h>);
 * wasmrm translates it to the QNX number before it replies to the client.
 *
 * Build as a WASI reactor (no main). The -threads target and -pthread give
 * the module a shared memory, which is what lets wasmrm's deadline stop the
 * module when it has been compiled ahead of time (docs/RESMGR.md):
 *   clang --target=wasm32-wasip1-threads -pthread -O2 -mexec-model=reactor \
 *         -Wl,--max-memory=4194304 -o dev.wasm dev.c
 */
#ifndef WASM_RESMGR_H
#define WASM_RESMGR_H

#include <stdint.h>
#include <string.h>

#ifndef RM_BUF_SIZE
#define RM_BUF_SIZE 4096
#endif

/* resmgr/native/nativerm.c defines this itself to build a guest natively */
#ifndef RM_EXPORT
#define RM_EXPORT(name) __attribute__((export_name(#name))) name
#endif

static uint8_t rm_io[RM_BUF_SIZE];

int32_t RM_EXPORT(rm_buf)(void) { return (int32_t)(uintptr_t)rm_io; }
int32_t RM_EXPORT(rm_buf_size)(void) { return RM_BUF_SIZE; }

int32_t RM_EXPORT(rm_read)(int64_t offset, int32_t max);
int32_t RM_EXPORT(rm_write)(int64_t offset, int32_t len);

/* Serve text[0..len) as the content of the device, like a small file. */
static inline int32_t
rm_reply(int64_t offset, int32_t max, const char *text, int32_t len)
{
    if (offset < 0 || offset >= len)
        return 0;
    if (max > len - (int32_t)offset)
        max = len - (int32_t)offset;
    memcpy(rm_io, text + offset, (size_t)max);
    return max;
}

/*
 * Optional: state that survives a restart. RM_STATE(object, id) names one
 * object. wasmrm keeps a copy of it after every call that returns and puts
 * the copy back into the fresh instance after a fault. After SIGHUP the copy
 * goes into the new module if that declares the same id and an object at
 * least as large, so a new version may append fields. The object has to be
 * plain data: no pointers.
 */
#define RM_STATE(object, id)                                              \
    int32_t RM_EXPORT(rm_state)(void)                                     \
    {                                                                     \
        return (int32_t)(uintptr_t)&(object);                             \
    }                                                                     \
    int32_t RM_EXPORT(rm_state_size)(void) { return (int32_t)sizeof(object); } \
    int32_t RM_EXPORT(rm_state_id)(void) { return (int32_t)(id); }

#endif /* WASM_RESMGR_H */
