# Upstreaming plan

The port is not in WAMR yet. This is what has been done to make it ready and
what is left.

## Someone else's pull request is already open

While preparing a pull request on 2026-12-16 I found
[#5200 "Add QNX 8.0 platform support"](https://github.com/bytecodealliance/wasm-micro-runtime/pull/5200),
opened by another contributor and waiting for review. It adds the same two
directories and handles the same main differences (`__tls()` stack bounds,
`MAP_BELOW`, zero length `mprotect`, no `d_type`, no `preadv`/`pwritev`). I
wrote this port without knowing about it.

I did not open a second pull request for the same files. From reading #5200,
these are the parts of this port it does not have, and they are what I plan
to offer once the platform is in `main` (or to its author before that, if
that is welcome):

| Topic | This port | #5200 |
| --- | --- | --- |
| File type in WASI `fd_readdir` | `dircntl(D_FLAG_STAT)` so `readdir()` returns the type, `fstatat()` only as a fallback | `fstatat()` for every entry |
| `linkat`/`symlinkat` with a trailing slash | QNX's `ENOTDIR` is translated to the `ENOENT` the WASI tests expect | not handled |
| Toolchain file and a QNX section in the build documentation | included | in the author's own repository |
| Run on a target | x86_64 and aarch64le, WASI test suite 66 of 69 on each | x86_64; aarch64le compiled only |

#5200 has things this port lacks: its `MAP_BELOW` path checks the returned
address and falls back, and it fixes `%p` in the built-in libc (QNX prints
`%p` without the `0x` prefix). Both are better than what is here. The two
ports compute the stack boundary slightly differently (this one adds the
guard size); I checked with a probe that #5200's boundary is correct, so
that is not a defect in it.

### Measured on WAMR main (2026-12-16)

Both were run on WAMR `main` at `e14f7458`, on both targets, with the
interpreter and with AOT (`wamrc` built from the same commit). #5200 needed
three typedefs that `main` added after it was opened (`os_poll_file_handle`,
`os_nfds_t`, `os_timespec`) before it would compile; nothing else was
changed in it.

| | x86_64 interp | x86_64 AOT | aarch64le interp | aarch64le AOT |
| --- | --- | --- | --- | --- |
| #5200 | 64 of 69 | 64 of 69 | 64 of 69 | 64 of 69 |
| #5200 + `patches/upstream/0001-qnx-trailing-slash-errno.patch` | 66 of 69 | 66 of 69 | 66 of 69 | 66 of 69 |
| this port | 66 of 69 | 66 of 69 | 66 of 69 | 66 of 69 |

The two tests the patch fixes are `path_link` and
`path_symlink_trailing_slashes`. The patch is 42 added lines in
`posix_file.c` and applies on top of #5200. It is open as
[#5282](https://github.com/wasm-micro-runtime/wasm-micro-runtime/pull/5282);
it is inside `#if defined(__QNX__)`, so it can be merged before or after
#5200. The full table, with the failing
test names: `tests/results/upstream-5200-comparison.txt`.

The sections below describe the state of this port's patch as it stands.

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
