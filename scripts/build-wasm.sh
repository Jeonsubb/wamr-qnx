#!/bin/sh
# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Rebuild the WebAssembly modules in prebuilt/ from source with wasi-sdk.
#   WASI_SDK_PATH=/opt/wasi-sdk sh scripts/build-wasm.sh
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
CC=${WASI_SDK_PATH:?set WASI_SDK_PATH to a wasi-sdk install}/bin/clang
OUT=${1:-$HERE/prebuilt}
mkdir -p "$OUT"

for src in hello escape; do
    "$CC" --target=wasm32-wasip1 -O2 -Wall -o "$OUT/$src.wasm" \
        "$HERE/examples/hello/$src.c"
done
for src in oob recurse; do
    "$CC" --target=wasm32-wasip1 -O1 -Wall -o "$OUT/$src.wasm" \
        "$HERE/examples/traps/$src.c"
done
# Resource manager guests are WASI reactors: no main(), exported functions
for src in stats stats_v2; do
    "$CC" --target=wasm32-wasip1 -O2 -Wall -mexec-model=reactor \
        -o "$OUT/$src.wasm" "$HERE/resmgr/guest/$src.c"
done
ls -l "$OUT"
