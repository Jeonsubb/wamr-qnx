# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# wasmrm: QNX resource manager that runs its device logic in WebAssembly.
#
#   source <sdp>/qnxsdp-env.sh
#   cmake -DWAMR_ROOT_DIR=<wamr tree with the QNX port applied> \
#         -DCMAKE_TOOLCHAIN_FILE=<wamr>/product-mini/platforms/qnx/qnx.toolchain.cmake \
#         -DQNX_ARCH=x86_64 <this dir>

cmake_minimum_required (VERSION 3.14)
project (wasmrm C ASM)

if (NOT DEFINED WAMR_ROOT_DIR)
  message (FATAL_ERROR "Pass -DWAMR_ROOT_DIR=<wasm-micro-runtime with the QNX port>")
endif ()
if (NOT CMAKE_BUILD_TYPE)
  set (CMAKE_BUILD_TYPE Release)
endif ()

set (WAMR_BUILD_PLATFORM "qnx")
if (CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)")
  set (WAMR_BUILD_TARGET "AARCH64")
else ()
  set (WAMR_BUILD_TARGET "X86_64")
endif ()
set (WAMR_BUILD_INTERP 1)
set (WAMR_BUILD_FAST_INTERP 1)
set (WAMR_BUILD_AOT 1)
set (WAMR_BUILD_LIBC_BUILTIN 1)
set (WAMR_BUILD_LIBC_WASI 1)
set (WAMR_BUILD_SIMD 1)
set (WAMR_BUILD_REF_TYPES 1)
# The watchdog stops a running guest through the thread manager's
# terminate flag, which the interpreter polls at loops and calls. AOT code
# only contains those checks when the module has a shared memory (see
# docs/RESMGR.md), hence the shared memory feature.
set (WAMR_BUILD_THREAD_MGR 1)
set (WAMR_BUILD_SHARED_MEMORY 1)

include (${WAMR_ROOT_DIR}/build-scripts/runtime_lib.cmake)
add_library (vmlib STATIC ${WAMR_RUNTIME_LIB_SOURCE})

add_executable (wasmrm wasmrm.c)
target_compile_options (wasmrm PRIVATE -Wall -Wextra)
target_link_libraries (wasmrm vmlib -lm -lsocket)

# For the side by side demo: the same GPS parser as native code in an
# ordinary resource manager, and the client monitor that watches both
add_executable (nativerm native/nativerm.c)
target_compile_options (nativerm PRIVATE -Wall -Wextra)
add_executable (devmon ${CMAKE_CURRENT_LIST_DIR}/../tools/devmon.c)
target_compile_options (devmon PRIVATE -Wall -Wextra)
