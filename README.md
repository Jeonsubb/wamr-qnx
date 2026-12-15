# wamr-qnx: WebAssembly on QNX 8.0

A port of the [WebAssembly Micro Runtime](https://github.com/bytecodealliance/wasm-micro-runtime)
(WAMR 2.4.6) to QNX OS 8.0, and a small tool built on top of it: `wasmrm`, a
QNX resource manager whose device logic is a WebAssembly module.

When I started, I could not find a WebAssembly runtime among the open source
ports for QNX. With this one, a `.wasm` file built once on any machine runs on a QNX target inside a
sandbox that can only touch the directories it was handed. It runs either in
the interpreter or as ahead-of-time compiled native code.

Demo video (under three minutes): https://youtu.be/jMdz0-nX9yo

What is in the repository:

| Path | What it is |
| --- | --- |
| `port/` | QNX platform layer for WAMR and the `iwasm` build for QNX (new files) |
| `patches/` | The changes QNX needed in WAMR's shared POSIX code (one patch, 151 added lines) |
| `resmgr/` | `wasmrm`, the resource manager host, and example guests |
| `tests/` | Runner for the official WASI test suite over ssh, the result files, and the small native probes used to pin down QNX behaviour |
| `scripts/` | Build, QEMU and test helpers |
| `docs/` | [Porting notes](docs/PORTING_NOTES.md), [wasmrm design](docs/RESMGR.md), [how to run the tests](docs/TESTING.md) |
| `prebuilt/` | The example `.wasm` modules, so the demo runs without installing wasi-sdk |

## Status

| | x86_64 | aarch64le |
| --- | --- | --- |
| Builds with QNX SDP 8.0 (`qcc` 12.2.0) | yes | yes |
| Runs on a target | yes, QNX 8.0 in QEMU (`mkqnximage`) | not run, I had no aarch64 target |
| WASI test suite, interpreter | 66 of 69 pass | not run |
| WASI test suite, AOT | 66 of 69 pass | not run |
| Memory and stack overflow traps (signal based) | work | not run |

The three failing tests check nanosecond file timestamps; see
[Test results](#test-results). The patch leaves other platforms alone: the
patched tree built for Linux still passes all 69.

## Build

You need QNX SDP 8.0 on a Linux host, CMake 3.14 or newer, and git.

```sh
source ~/qnx800/qnxsdp-env.sh
git clone https://github.com/Jeonsubb/wamr-qnx.git
cd wamr-qnx
sh scripts/build.sh x86_64        # or: sh scripts/build.sh aarch64le
```

The script fetches WAMR at tag `WAMR-2.4.6`, copies `port/` into it, applies
`patches/` and builds two programs into `build/<arch>/`:

- `iwasm`, the command line runtime
- `wasmrm`, the resource manager host

To use an existing WAMR checkout, set `WAMR_DIR`. Extra CMake options for
iwasm go in `IWASM_CMAKE_ARGS`. The WAMR build downloads the simde headers
the first time it is configured, so the build host needs network access.

## Run

Copy the binaries and the example modules to the target. With the QEMU image
from `scripts/run-qemu.sh` (see [docs/TESTING.md](docs/TESTING.md)), ssh
listens on port 2222:

```sh
scp -O -P 2222 build/x86_64/iwasm build/x86_64/wasmrm prebuilt/*.wasm root@localhost:/data/demo/
```

On the target:

```
# cd /data/demo
# ./iwasm --dir=. hello.wasm
Hello from WebAssembly on QNX! argc=1 time=1797337576
read back: written by wasm
```

### Sandbox

A module sees only the directories named with `--dir`. `escape.wasm` tries
three paths; run from `/data/demo/sandbox`, which holds `note.txt`:

```
# ../iwasm --dir=. ../escape.wasm
open /etc/passwd        -> No such file or directory
open ../../etc/passwd   -> Capabilities insufficient
open note.txt           -> ok
```

### Ahead-of-time compilation

`wamrc` (from the WAMR release page, or built from the WAMR tree) runs on the
build host. Because it cross compiles, name the target CPU:

```sh
wamrc --target=x86_64 --cpu=x86-64-v2 -o hello.aot hello.wasm
```

`iwasm hello.aot` then runs native code on the target. Faults in that native
code are still caught and reported as WebAssembly traps:

```
# ./iwasm oob.aot
before
Exception: out of bounds memory access
# ./iwasm recurse.aot
recursing
Exception: native stack overflow
```

## wasmrm: a resource manager written in WebAssembly

On QNX, drivers and services are ordinary processes that register a path and
answer messages. `wasmrm` keeps that part in native code and moves the device
logic into a WebAssembly module:

```
# ./wasmrm -v /dev/wasm/stats dev.wasm &
wasmrm: loaded dev.wasm (138471 bytes, bytecode), I/O buffer 4096 bytes
wasmrm: serving /dev/wasm/stats (pid 34885660)
# ls -l /dev/wasm
crw-rw-rw-  1 root root 0,   1 2026-12-15 12:40 stats
# echo "21.5 22.1 23.4" > /dev/wasm/stats
# cat /dev/wasm/stats
count=3 min=21.50 max=23.40 mean=22.333
```

The example guest has a command that writes through a wild pointer. The write
traps inside the sandbox, the client gets `EIO`, and `wasmrm` starts a fresh
instance. The path and every open file descriptor stay valid:

```
# echo crash > /dev/wasm/stats
wasmrm: guest trapped in rm_write(): Exception: out of bounds memory access
wasmrm: guest restarted (trap #1), device stays up
# cat /dev/wasm/stats
count=0
```

The logic can be replaced while clients keep the device open. Copy a new
module over the old one and send `SIGHUP`:

```
# cp stats_v2.wasm dev.wasm
# slay -s SIGHUP wasmrm
wasmrm: loaded dev.wasm (138580 bytes, bytecode), I/O buffer 4096 bytes
# echo "1 2 3 4" > /dev/wasm/stats
# cat /dev/wasm/stats
v2 count=4 min=1.00 max=4.00 mean=2.500 stddev=1.118 last=4.00
```

A guest is one C file of about 80 lines (`resmgr/guest/stats.c`). It is built
once and the same file works with the interpreter, or as AOT code after
`wamrc`. The guest ABI and the limits of the current host are in
[docs/RESMGR.md](docs/RESMGR.md).

## Test results

The runner in `tests/` copies the official
[wasi-testsuite](https://github.com/WebAssembly/wasi-testsuite) (wasm32-wasip1,
C, Rust and AssemblyScript suites) to the target and runs every module there.
Three tests are skipped because the upstream expectations file for WAMR skips
them.

| Build | Tests run | Passed | Failed |
| --- | --- | --- | --- |
| QNX 8.0 x86_64 in QEMU, interpreter | 69 | 66 | 3 |
| QNX 8.0 x86_64 in QEMU, AOT | 69 | 66 | 3 |

The three failures are `fd_filestat_set`, `path_filestat` and
`symlink_filestat` from the Rust suite. Each sets a file time with a
nanosecond part and reads it back. On the QEMU image the value comes back
rounded down to a whole second. `tests/probes/tsprobe.c` shows the same
result from a plain C program without WAMR, on both `/data` (qnx6) and
`/dev/shmem`, so I left the runtime alone and list them here as known
differences.

Per-test results are in `tests/results/`, together with the regression run
of the patched tree on Linux. How to reproduce:
[docs/TESTING.md](docs/TESTING.md).

## What QNX needed

Most of WAMR's POSIX layer works unchanged. These are the places where it did
not, each explained in [docs/PORTING_NOTES.md](docs/PORTING_NOTES.md):

- no `preadv`/`pwritev`
- `struct dirent` has no `d_type`; the port asks the directory stream for
  stat data with `dircntl(D_FLAG_STAT)` instead
- no `pthread_getattr_np`; stack bounds come from the thread local storage
  block
- no `MAP_32BIT`, which the x86_64 AOT loader relies on
- `mprotect()` with length zero fails
- `linkat`/`symlinkat` report a different errno for a trailing slash
- linking needs `-lsocket`, headers need `_QNX_SOURCE`

## Limitations

- aarch64le is build-tested only.
- WASI threads, the WAMR pthread library, WASI sockets and `--native-lib` are
  compiled as upstream ships them but I have not tested them on QNX.
- The LLVM JIT and Fast JIT are off. AOT covers the native code path.
- `wasmrm` serves one path per process on a single thread and implements
  `read` and `write` only.

## License

Apache License 2.0 with LLVM exception, the same as WAMR. See `LICENSE` and
`NOTICE`. The repository contains no QNX code; you need your own QNX SDP 8.0
license to build it.
