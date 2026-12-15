#!/bin/sh
# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Boot a QNX 8.0 image made by mkqnximage, with ssh on localhost:2222.
# Run it from the directory mkqnximage was run in.
#
#   mkdir ~/qnx-image && cd ~/qnx-image
#   mkqnximage --type=qemu --arch=x86_64 --hostname=qnx-wamr \
#              --data-size=900 --data-inodes=40000 --build
#   sh /path/to/wamr-qnx/scripts/run-qemu.sh              # x86_64
#   sh /path/to/wamr-qnx/scripts/run-qemu.sh aarch64le    # aarch64le image
#
# The larger /data partition is only needed for the WASI test suite.
# SSH_PORT changes the forwarded port. Add "-accel kvm" (or hvf/whpx) as an
# extra argument where the host supports it for the guest architecture.
ARCH=x86_64
case "$1" in
    x86_64 | aarch64le) ARCH=$1; shift ;;
esac
PORT=${SSH_PORT:-2222}

if [ "$ARCH" = aarch64le ]; then
    exec qemu-system-aarch64 -machine virt-4.2 -cpu cortex-a57 -smp 2 -m 1G \
        -drive file=output/disk-qemu.vmdk,if=none,id=drv0 \
        -device virtio-blk-device,drive=drv0 \
        -netdev user,id=net0,hostfwd=tcp::$PORT-:22 \
        -device virtio-net-device,netdev=net0,mac=52:54:00:95:46:d9 \
        -object rng-random,filename=/dev/urandom,id=rng0 \
        -device virtio-rng-device,rng=rng0 \
        -kernel output/ifs.bin -nographic -serial mon:stdio "$@"
fi
exec qemu-system-x86_64 -smp 2 -cpu max -m 1G \
    -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
    -netdev user,id=net0,hostfwd=tcp::$PORT-:22 \
    -device virtio-net-pci,netdev=net0,mac=52:54:00:58:a7:03 \
    -object rng-random,filename=/dev/urandom,id=rng0 \
    -device virtio-rng-pci,rng=rng0 \
    -kernel output/ifs.bin -nographic -serial mon:stdio "$@"
