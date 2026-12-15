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
# Resource manager guests are WASI reactors: no main(), exported functions.
# They are built with a shared memory (the -threads target and -pthread)
# because that is what makes wamrc emit the stop checks the wasmrm deadline
# relies on when the module is compiled ahead of time. The guests do not
# start threads.
for src in hello_dev stats stats_v2 gps_v1 gps_v2; do
    "$CC" --target=wasm32-wasip1-threads -pthread -O2 -Wall \
        -mexec-model=reactor -Wl,--max-memory=4194304 \
        -o "$OUT/$src.wasm" "$HERE/resmgr/guest/$src.c"
done
# WASI threads example: the memory is shared and imported, as wasi-libc's
# thread start-up expects
"$CC" --target=wasm32-wasip1-threads -pthread -O2 -Wall \
    -Wl,--import-memory,--export-memory,--max-memory=4194304 \
    -o "$OUT/threads.wasm" "$HERE/examples/threads/threads.c"
# The Rust guest, if a Rust toolchain with the wasm32-unknown-unknown target
# is installed (rustup target add wasm32-unknown-unknown)
if command -v cargo >/dev/null 2>&1; then
    (cd "$HERE/resmgr/guest-rust" \
        && cargo build --release --target wasm32-unknown-unknown) || exit 1
    cp "$HERE/resmgr/guest-rust/target/wasm32-unknown-unknown/release/crc32dev.wasm" \
        "$OUT/crc32.wasm"
else
    echo "cargo not found: keeping the existing $OUT/crc32.wasm"
fi
ls -l "$OUT"
