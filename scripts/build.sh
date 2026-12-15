#!/bin/sh
# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Build iwasm and wasmrm for QNX 8.0.
#
#   source ~/qnx800/qnxsdp-env.sh
#   sh scripts/build.sh              # x86_64
#   sh scripts/build.sh aarch64le
#
# Fetches WAMR at the pinned tag into build/wasm-micro-runtime (or uses
# $WAMR_DIR), copies the QNX platform files in and applies patches/.
set -e

ARCH=${1:-x86_64}
WAMR_TAG=WAMR-2.4.6
HERE=$(cd "$(dirname "$0")/.." && pwd)
WAMR_DIR=${WAMR_DIR:-$HERE/build/wasm-micro-runtime}
OUT=$HERE/build/$ARCH

case "$ARCH" in
    x86_64 | aarch64le) ;;
    *) echo "usage: $0 [x86_64|aarch64le]" >&2; exit 2 ;;
esac
if [ -z "$QNX_HOST" ] || [ -z "$QNX_TARGET" ]; then
    echo "QNX_HOST/QNX_TARGET are not set. Run: source <sdp>/qnxsdp-env.sh" >&2
    exit 1
fi

if [ ! -d "$WAMR_DIR" ]; then
    git clone --depth 1 --branch "$WAMR_TAG" \
        https://github.com/bytecodealliance/wasm-micro-runtime.git "$WAMR_DIR"
fi

# New files: the QNX platform layer and the iwasm product for QNX
cp -Rp "$HERE/port/." "$WAMR_DIR/"
# Changes to files shared by all POSIX platforms
for p in "$HERE"/patches/*.patch; do
    if git -C "$WAMR_DIR" apply --reverse --check "$p" 2>/dev/null; then
        echo "already applied: $(basename "$p")"
    else
        git -C "$WAMR_DIR" apply "$p"
        echo "applied: $(basename "$p")"
    fi
done

GEN=""
command -v ninja >/dev/null 2>&1 && GEN="-GNinja"
TOOLCHAIN=$WAMR_DIR/product-mini/platforms/qnx/qnx.toolchain.cmake

cmake $GEN -S "$WAMR_DIR/product-mini/platforms/qnx" -B "$OUT/obj-iwasm" \
    -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" -DQNX_ARCH="$ARCH" $IWASM_CMAKE_ARGS
cmake --build "$OUT/obj-iwasm"

cmake $GEN -S "$HERE/resmgr" -B "$OUT/obj-wasmrm" -DWAMR_ROOT_DIR="$WAMR_DIR" \
    -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" -DQNX_ARCH="$ARCH"
cmake --build "$OUT/obj-wasmrm"

cp -L "$OUT/obj-iwasm/iwasm" "$OUT/obj-wasmrm/wasmrm" \
    "$OUT/obj-wasmrm/nativerm" "$OUT/obj-wasmrm/devmon" "$OUT/"
echo
echo "built: $OUT/iwasm  $OUT/wasmrm"
