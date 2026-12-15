/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * Calls qnx_uname() from the native library in qnxinfo.c:
 *   iwasm --native-lib=./libqnxinfo.so nativeapp.wasm
 */
#include <stdio.h>

__attribute__((import_module("env"), import_name("qnx_uname")))
int qnx_uname(char *buf, unsigned len);

int
main(void)
{
    char buf[96];

    if (qnx_uname(buf, sizeof(buf)) < 0) {
        puts("qnx_uname failed");
        return 1;
    }
    printf("native library says: %s\n", buf);
    return 0;
}
