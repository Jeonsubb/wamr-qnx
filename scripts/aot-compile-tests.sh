#!/bin/sh
# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Compile every module of the WASI test suite to AOT with wamrc.
#   sh scripts/aot-compile-tests.sh <wasi-testsuite>/tests <out-dir> [wamrc args]
# wamrc runs on the build host, so name the target CPU explicitly.
set -e
SUITE=${1:?usage: $0 <wasi-testsuite/tests> <out-dir> [wamrc args]}
OUT=${2:?usage: $0 <wasi-testsuite/tests> <out-dir> [wamrc args]}
shift 2
[ $# -gt 0 ] || set -- --target=x86_64 --cpu=x86-64-v2
WAMRC=${WAMRC:-wamrc}

for suite in c rust assemblyscript; do
    mkdir -p "$OUT/$suite"
    for wasm in "$SUITE/$suite"/testsuite/wasm32-wasip1/*.wasm; do
        name=$(basename "$wasm" .wasm)
        "$WAMRC" "$@" -o "$OUT/$suite/$name.aot" "$wasm" >/dev/null \
            || { echo "wamrc failed: $suite/$name" >&2; exit 1; }
    done
done
echo "AOT files are in $OUT"
