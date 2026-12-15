#!/bin/sh
# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Compile the example modules in prebuilt/ ahead of time for both QNX
# architectures, into prebuilt/x86_64 and prebuilt/aarch64le.
#   WAMRC=/path/to/wamrc sh scripts/build-aot.sh
# Use wamrc 2.4.6, the version of the runtime.
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
WAMRC=${WAMRC:-wamrc}

for arch in x86_64 aarch64le; do
    case "$arch" in
        x86_64) TARGET="--target=x86_64 --cpu=x86-64-v2" ;;
        aarch64le) TARGET="--target=aarch64v8" ;;
    esac
    mkdir -p "$HERE/prebuilt/$arch"
    for m in hello oob recurse; do
        "$WAMRC" $TARGET -o "$HERE/prebuilt/$arch/$m.aot" \
            "$HERE/prebuilt/$m.wasm" >/dev/null
    done
    # --enable-multi-thread: thread support for threads.wasm, and the stop
    # checks the wasmrm deadline needs in stats.wasm (docs/RESMGR.md)
    for m in stats threads; do
        "$WAMRC" $TARGET --enable-multi-thread \
            -o "$HERE/prebuilt/$arch/$m.aot" "$HERE/prebuilt/$m.wasm" >/dev/null
    done
done
ls -l "$HERE/prebuilt/x86_64" "$HERE/prebuilt/aarch64le"
