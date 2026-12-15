/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * A native library for `iwasm --native-lib=`: it gives WebAssembly modules
 * one host function, qnx_uname(), which returns what uname() says on the
 * target. Built with qcc as a shared object.
 */
#include <stdio.h>
#include <sys/utsname.h>

#include "wasm_export.h"

/* "(*~)i": a buffer and its length, checked by the runtime before the call */
static int32_t
qnx_uname_wrapper(wasm_exec_env_t exec_env, char *buf, uint32_t len)
{
    struct utsname u;

    (void)exec_env;
    if (len == 0 || uname(&u) != 0)
        return -1;
    return (int32_t)snprintf(buf, len, "%s %s %s", u.sysname, u.release,
                             u.machine);
}

static NativeSymbol native_symbols[] = {
    { "qnx_uname", qnx_uname_wrapper, "(*~)i", NULL },
};

uint32_t
get_native_lib(char **p_module_name, NativeSymbol **p_native_symbols)
{
    *p_module_name = "env";
    *p_native_symbols = native_symbols;
    return sizeof(native_symbols) / sizeof(native_symbols[0]);
}
