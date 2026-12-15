/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * The smallest wasmrm guest: a device that reads as one line of text and
 * swallows whatever is written to it. Start from this file for your own.
 *
 *   wasmrm /dev/wasm/hello hello_dev.wasm &
 *   cat /dev/wasm/hello          -> hello from wasm
 */
#include "wasm_resmgr.h"

static const char text[] = "hello from wasm\n";

int32_t
rm_read(int64_t offset, int32_t max)
{
    return rm_reply(offset, max, text, sizeof(text) - 1);
}

int32_t
rm_write(int64_t offset, int32_t len)
{
    (void)offset;
    return len; /* accept and ignore */
}
