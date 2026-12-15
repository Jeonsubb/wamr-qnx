#!/bin/sh
# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Boot a QNX 8.0 x86_64 image made by mkqnximage, with ssh on localhost:2222.
#
#   mkdir ~/qnx-image && cd ~/qnx-image
#   mkqnximage --type=qemu --arch=x86_64 --hostname=qnx-wamr \
#              --data-size=900 --data-inodes=40000 --build
#   sh /path/to/wamr-qnx/scripts/run-qemu.sh     # from ~/qnx-image
#
# The larger /data partition is only needed for the WASI test suite.
# Add "-accel kvm" (or hvf/whpx) where the host supports it.
exec qemu-system-x86_64 -smp 2 -cpu max -m 1G \
    -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
    -netdev user,id=net0,hostfwd=tcp::2222-:22 \
    -device virtio-net-pci,netdev=net0,mac=52:54:00:58:a7:03 \
    -object rng-random,filename=/dev/urandom,id=rng0 \
    -device virtio-rng-pci,rng=rng0 \
    -kernel output/ifs.bin -nographic -serial mon:stdio "$@"
