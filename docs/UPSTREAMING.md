# Upstreaming plan

The port is not in WAMR yet. This is what has been done to make it ready and
what is left.

## Checked

- The port was developed against the release tag `WAMR-2.4.6`.
- On 2026-12-15 I copied `port/` into WAMR `main` at commit `e14f7458`
  (2026-12-09) and applied `patches/0001-posix-platform-QNX-8.0-support.patch`
  with `git apply --check`: it applies without changes, and `iwasm` builds for
  QNX x86_64 and aarch64le from that tree. The script and its output are in
  `tests/results/upstream-main-check.txt`.
- Every change to shared files is inside `#if defined(__QNX__)` or behind a
  feature test (`defined(MAP_32BIT)`), so other platforms compile the same
  code as before. The patched tree was also built and run for Linux as a
  regression check (`tests/results/linux-arm64-baseline.json`).
- New files carry the Apache-2.0 WITH LLVM-exception SPDX header WAMR uses.

## Proposed pull requests

Small ones, in this order, so each can be reviewed on its own:

1. `core/shared/platform/qnx/` and `product-mini/platforms/qnx/`: the
   platform directory, the toolchain file and the iwasm build. New files
   only.
2. `posix_file.c`: `dircntl(D_FLAG_STAT)` based `os_readdir`, the trailing
   slash errno, no `preadv`/`pwritev`.
3. `posix_thread.c`: stack boundary from `__tls()`.
4. `posix_memmap.c`: `MAP_BELOW` for `MMAP_MAP_32BIT`, zero length
   `os_mprotect`.
5. Documentation: a QNX entry in WAMR's list of supported platforms and a
   build section in `doc/build_wamr.md`.

`wasmrm` stays in this repository, as an application built on the runtime.

## Open points to raise with the maintainers

- CI. WAMR builds every platform in GitHub Actions. QNX SDP needs a licence,
  so a hosted runner cannot build it. Options: a self-hosted runner, or a
  compile-only job against the QNX headers if that can be licensed.
- `wasm_runtime_terminate()` and AOT: the flag checks are only emitted for
  modules with a shared memory. For embedders that want to stop a single
  threaded AOT guest (what `wasmrm` does) an option to emit them always would
  help. I would open an issue for that separately from the port.
- File times: three WASI tests fail on QNX because the filesystems of the
  test image keep whole seconds. The upstream expectations file could list
  them for QNX the way it lists platform differences for others.

## QNX side

QNX keeps build recipes for open source projects in
[qnx-ports/build-files](https://github.com/qnx-ports/build-files). Once the
port is in WAMR, a recipe there is a few lines that do what
`scripts/build.sh` does.
