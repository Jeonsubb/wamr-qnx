# Copyright (C) 2026 Donghun Jeon.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# CMake toolchain file for QNX SDP 8.0 (qcc/q++).
#
#   source ~/qnx800/qnxsdp-env.sh
#   cmake -DCMAKE_TOOLCHAIN_FILE=qnx.toolchain.cmake -DQNX_ARCH=x86_64 ..
#   cmake -DCMAKE_TOOLCHAIN_FILE=qnx.toolchain.cmake -DQNX_ARCH=aarch64le ..

if (NOT DEFINED ENV{QNX_HOST} OR NOT DEFINED ENV{QNX_TARGET})
  message (FATAL_ERROR "QNX_HOST/QNX_TARGET are not set. Run: source <sdp>/qnxsdp-env.sh")
endif ()

if (NOT DEFINED QNX_ARCH)
  set (QNX_ARCH "x86_64")
endif ()
# try_compile() re-reads this file in a fresh CMake, so pass QNX_ARCH along
set (CMAKE_TRY_COMPILE_PLATFORM_VARIABLES QNX_ARCH)

set (CMAKE_SYSTEM_NAME QNX)
set (CMAKE_SYSTEM_VERSION 8.0.0)

if (QNX_ARCH STREQUAL "x86_64")
  set (CMAKE_SYSTEM_PROCESSOR x86_64)
  set (QNX_QCC_TARGET gcc_ntox86_64)
elseif (QNX_ARCH STREQUAL "aarch64le")
  set (CMAKE_SYSTEM_PROCESSOR aarch64)
  set (QNX_QCC_TARGET gcc_ntoaarch64le)
else ()
  message (FATAL_ERROR "Unsupported QNX_ARCH: ${QNX_ARCH} (use x86_64 or aarch64le)")
endif ()

set (CMAKE_C_COMPILER qcc)
set (CMAKE_C_COMPILER_TARGET ${QNX_QCC_TARGET})
set (CMAKE_CXX_COMPILER q++)
set (CMAKE_CXX_COMPILER_TARGET ${QNX_QCC_TARGET})
set (CMAKE_ASM_COMPILER qcc)
set (CMAKE_ASM_COMPILER_TARGET ${QNX_QCC_TARGET})

set (CMAKE_SYSROOT $ENV{QNX_TARGET})
set (CMAKE_FIND_ROOT_PATH $ENV{QNX_TARGET} $ENV{QNX_TARGET}/${QNX_ARCH})
set (CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set (CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set (CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set (CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
