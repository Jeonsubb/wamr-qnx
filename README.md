# wamr-qnx: WebAssembly on QNX 8.0

A port of the [WebAssembly Micro Runtime](https://github.com/bytecodealliance/wasm-micro-runtime)
(WAMR 2.4.6) to QNX OS 8.0, and a tool built on it: `wasmrm`, a QNX resource
manager whose device logic is a WebAssembly module.

- **Port:** `iwasm` runs WASI modules on QNX 8.0 x86_64 and aarch64le
  targets, with the interpreter and as ahead-of-time compiled native code.
  Of the 72 tests in the official WASI test suite, 3 are skipped by the
  upstream expectations for WAMR and 66 of the other 69 pass on each target.
  WASI threads work.
- **wasmrm:** a guest that crashes or never returns is contained and
  restarted, the device path stays up, and the guest can be replaced while
  clients have the device open. 52 checks run on the target.
- **Upstream:** not submitted yet. The patch applies unchanged to WAMR `main`
  and builds there; the plan is in [docs/UPSTREAMING.md](docs/UPSTREAMING.md).

Why on QNX. QNX systems are built from processes supplied by different
parties: an integrator, a board vendor, the maker of a sensor. A resource
manager is the usual way to put such a part behind a path. WebAssembly lets
the integrator accept that part as a `.wasm` file instead of native code:
it has no access to anything it was not handed, the host can put a time
limit on every call into it, and it can be updated in the field without
rebuilding the native image. Before starting I looked through the ports in
[qnx-ports/build-files](https://github.com/qnx-ports/build-files) (December
2026) and did not find a WebAssembly runtime.

Why a real-time OS. The time limit rests on QNX scheduling. A timer pulse
wakes a watchdog thread that keeps a fixed `SCHED_FIFO` priority above the
clients, so a spinning guest is stopped at its deadline even on one CPU with
the client running above the server's own priority (the "priority" case in
`tests/test_wasmrm.sh`).

Demo video (under three minutes): https://youtu.be/DqOKZaVoMO0

## What it looks like

`wasmrm` registers a path like any resource manager and forwards `read` and
`write` to a WebAssembly guest. The session below is from a QNX 8.0 target.
The guest is `stats.wasm`, about 90 lines of C (`resmgr/guest/stats.c`).

```
# cp stats.wasm dev.wasm
# ./wasmrm -t 200 /dev/wasm/stats dev.wasm &
wasmrm: loaded dev.wasm (136275 bytes, bytecode), I/O buffer 4096 bytes
wasmrm: serving /dev/wasm/stats (pid 107380759), deadline 200 ms per guest call
# echo "21.5 22.1 23.4" > /dev/wasm/stats
# cat /dev/wasm/stats
count=3 min=21.50 max=23.40 mean=22.333
```

The guest writes through a wild pointer. The client gets `EIO`, the guest is
restarted, the path and every open file descriptor stay valid. (The write
goes through `cat` because the shell's `echo` does not print the error.)

```
# echo crash | cat > /dev/wasm/stats
wasmrm: guest trapped in rm_write(): Exception: out of bounds memory access
wasmrm: guest restarted (fault #1), device stays up
cat: xwrite: Input/output error
# cat /dev/wasm/stats
count=0
```

The guest enters an endless loop. A QNX timer sends a pulse to a watchdog
thread, the guest is stopped, the client gets `ETIMEDOUT`:

```
# echo spin | cat > /dev/wasm/stats
wasmrm: guest missed the 200 ms deadline in rm_write(), stopped
wasmrm: guest restarted (fault #2), device stays up
cat: xwrite: Connection timed out
# echo 5 > /dev/wasm/stats; cat /dev/wasm/stats
count=1 min=5.00 max=5.00 mean=5.000
```

The logic is replaced while the device stays registered:

```
# cp stats_v2.wasm dev.wasm
# slay -s SIGHUP wasmrm
wasmrm: loaded dev.wasm (136348 bytes, bytecode), I/O buffer 4096 bytes
# echo "1 2 3 4" > /dev/wasm/stats
# cat /dev/wasm/stats
v2 count=4 min=1.00 max=4.00 mean=2.500 stddev=1.118 last=4.00
```

The host's view is a second path, readable with `cat`:

```
# cat /dev/wasm/stats.info
module     dev.wasm (bytecode, 136348 bytes)
state      running
buffer     4096 bytes
deadline   200 ms
calls      13
traps      1
timeouts   1
instances  4
loads      2
last_fault rm_write: no return within 200 ms
```

A guest does not have to be C. `resmgr/guest-rust` is a `no_std` Rust guest,
5 KB, with no imports at all:

```
# ./wasmrm /dev/wasm/crc32 crc32.wasm &
wasmrm: loaded crc32.wasm (5215 bytes, bytecode), I/O buffer 4096 bytes
wasmrm: serving /dev/wasm/crc32 (pid 107667479), deadline 1000 ms per guest call
# printf 123456789 > /dev/wasm/crc32; cat /dev/wasm/crc32
crc32=cbf43926 bytes=9
```

How it works, how it compares with a native resource manager, the guest ABI
and the limits: [docs/RESMGR.md](docs/RESMGR.md). Writing your own guest step
by step: [docs/CODELAB.md](docs/CODELAB.md).

## Status

Rows 3 to 7 were run on the target named in row 2.

| | x86_64 | aarch64le |
| --- | --- | --- |
| Builds with QNX SDP 8.0 (`qcc` 12.2.0) | yes | yes |
| Target | QNX 8.0 in QEMU (`mkqnximage`, x86pc) | QNX 8.0 in QEMU (`mkqnximage`, QEMU_virt) |
| WASI test suite, interpreter | 66 of 69 pass | 66 of 69 pass |
| WASI test suite, AOT | 66 of 69 pass | 66 of 69 pass |
| Memory and stack overflow traps (signal based) | work | work |
| WASI threads (`examples/threads`) | work, interpreter and AOT | work, interpreter and AOT |
| `wasmrm` test script (`tests/test_wasmrm.sh`) | 52 of 52 pass | 52 of 52 pass |

The same three tests fail on both architectures. They check nanosecond file
timestamps; see [Test results](#test-results). I had no physical board, so
both targets are QEMU machines.

## Repository layout

| Path | What it is |
| --- | --- |
| `port/` | QNX platform layer for WAMR and the `iwasm` build for QNX (new files) |
| `patches/` | The changes QNX needed in WAMR's shared POSIX code (one patch, about 150 added lines) |
| `resmgr/` | `wasmrm`, the resource manager host, and example guests in C and Rust |
| `examples/` | Small WASI programs: hello, sandbox escape attempts, traps, threads |
| `tests/` | Runner for the official WASI test suite over ssh, the `wasmrm` test script, result files, and the native probes used to pin down QNX behaviour |
| `scripts/` | Build, QEMU and test helpers |
| `docs/` | [Porting notes](docs/PORTING_NOTES.md), [wasmrm design](docs/RESMGR.md), [codelab](docs/CODELAB.md), [how to run the tests](docs/TESTING.md), [upstreaming plan](docs/UPSTREAMING.md) |
| `prebuilt/` | The example `.wasm` modules, and `.aot` builds of five of them (hello, oob, recurse, stats, threads) for both architectures, so everything on this page runs without installing wasi-sdk, Rust or wamrc |

### Where the QNX specific code is

| QNX facility | Used for | Where |
| --- | --- | --- |
| `dispatch`, `resmgr`, `iofunc` layers | Registering `/dev/wasm/NAME` and `NAME.info`, the message loop, replies | `resmgr/wasmrm.c`: `main()`, `io_read()`, `io_write()`, `info_read()` |
| `resmgr_msgget()`, reply iovec | Copying client data straight into and out of guest memory | `resmgr/wasmrm.c`: `io_write()`, `io_read()` |
| `timer_create()` with `SIGEV_PULSE`, `ChannelCreate()`, `MsgReceivePulse()` | The deadline for guest calls | `resmgr/wasmrm.c`: `wd_start()`, `wd_main()`, `wd_set_timer()` |
| `_NTO_CHF_FIXED_PRIORITY`, explicit `SCHED_FIFO` priority | Keeping the watchdog above a guest that runs at the client's priority | `resmgr/wasmrm.c`: `wd_start()` |
| `dircntl(D_FLAG_STAT)`, `dirent_extra` records | File types from `readdir` without a `stat` per entry | `patches/`, `posix_file.c` |
| `__tls()` stack fields | Stack bounds for native stack overflow detection | `patches/`, `posix_thread.c` |
| `MAP_BELOW` | Placing AOT code where 32 bit relocations reach | `patches/`, `posix_memmap.c` |
| `qcc`, `mkqnximage` | Toolchain file, target images | `port/product-mini/platforms/qnx/qnx.toolchain.cmake`, `scripts/run-qemu.sh` |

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

Boot a target ([docs/TESTING.md](docs/TESTING.md) has the `mkqnximage` and
QEMU commands for both architectures) and copy the binaries and the example
modules to it. With `scripts/run-qemu.sh`, ssh listens on port 2222 (user
`root`, password `root` on a default image):

```sh
ssh -p 2222 root@localhost "mkdir -p /data/demo/sandbox && echo hi > /data/demo/sandbox/note.txt"
scp -O -P 2222 build/x86_64/iwasm build/x86_64/wasmrm prebuilt/*.wasm \
    prebuilt/x86_64/*.aot tests/test_wasmrm.sh root@localhost:/data/demo/
```

For an aarch64le target use `build/aarch64le` and `prebuilt/aarch64le`.

On the target:

```
# cd /data/demo
# ./iwasm --dir=. hello.wasm
Hello from WebAssembly on QNX! argc=1 time=1797344068
read back: written by wasm
```

### Sandbox

A module sees only the directories named with `--dir`. `escape.wasm` tries
three paths; run from `/data/demo/sandbox`, which holds `note.txt`:

```
# cd /data/demo/sandbox
# ../iwasm --dir=. ../escape.wasm
open /etc/passwd        -> No such file or directory
open ../../etc/passwd   -> Capabilities insufficient
open note.txt           -> ok
# cd /data/demo
```

### Ahead-of-time compilation

`prebuilt/<arch>/` has the examples compiled ahead of time. To compile your
own module you need `wamrc` 2.4.6, the same version as the runtime (from the
WAMR release page, or built from the WAMR tree). It runs on the build host
and cross compiles, so name the target CPU:

```sh
wamrc --target=x86_64 --cpu=x86-64-v2 -o hello.aot prebuilt/hello.wasm    # x86_64
wamrc --target=aarch64v8 -o hello.aot prebuilt/hello.wasm                 # aarch64le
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

### Threads

WASI threads are on by default. Each WebAssembly thread is a QNX thread:

```
# ./iwasm threads.wasm
threads=4 mutex_sum=400000 atomic_sum=400000 join_values=60
```

### wasmrm

The session at the top of this page can be typed in as it is. The test
script checks the same behaviour without a person watching. It uses its own
path, `/dev/wasm/t_stats`, and stops only the servers it started; the
`slay` is there to end the one from your own session first.

```
# slay wasmrm
# sh test_wasmrm.sh
ok 1 - bytecode: /dev/wasm/t_stats is a character device
ok 2 - bytecode: /dev/wasm/t_stats.info exists
ok 3 - bytecode: empty device reads count=0
...
# pass 52, fail 0
```

It also covers what the session does not show: a descriptor held open across
a restart, a rejected reload, the same cases against the AOT build of the
guest, and the deadline with the server bound to one CPU and the client at a
higher priority. Without `stats.aot` and `crc32.wasm` in the directory it
runs 29 checks instead of 52.

## Test results

The runner in `tests/` copies the official
[wasi-testsuite](https://github.com/WebAssembly/wasi-testsuite) (wasm32-wasip1,
C, Rust and AssemblyScript suites) to the target and runs the tests there.
The suite has 72 tests; three are not run because the upstream expectations
file for WAMR skips them, which leaves 69.

| Target | Mode | Run | Passed | Failed |
| --- | --- | --- | --- | --- |
| QNX 8.0 x86_64 | interpreter | 69 | 66 | 3 |
| QNX 8.0 x86_64 | AOT | 69 | 66 | 3 |
| QNX 8.0 aarch64le | interpreter | 69 | 66 | 3 |
| QNX 8.0 aarch64le | AOT | 69 | 66 | 3 |

The three failures are `fd_filestat_set`, `path_filestat` and
`symlink_filestat` from the Rust suite. Each sets a file time with a
nanosecond part and reads it back. On the QEMU images the value comes back
rounded down to a whole second. `tests/probes/tsprobe.c` shows the same
result from a plain C program without WAMR, on both `/data` (qnx6) and
`/dev/shmem`, so I left the runtime alone and list them here as known
differences.

Per-test results and the output of the `wasmrm` test script for both
architectures are in `tests/results/`. That directory also has a regression
run of the patched tree built for Linux, which is the check that the patch
leaves other platforms unchanged. How to reproduce: [docs/TESTING.md](docs/TESTING.md).

## What QNX needed

Most of WAMR's POSIX layer works unchanged. These are the places where it did
not, each explained with symptom, cause and fix in
[docs/PORTING_NOTES.md](docs/PORTING_NOTES.md):

- no `preadv`/`pwritev`
- `struct dirent` has no `d_type`; the port asks the directory stream for
  stat data with `dircntl(D_FLAG_STAT)` instead
- no `pthread_getattr_np`; stack bounds come from the thread local storage
  block
- no `MAP_32BIT`, which the x86_64 AOT loader relies on; `MAP_BELOW` does
  the job
- `mprotect()` with length zero fails
- `linkat`/`symlinkat` report a different errno for a trailing slash
- linking needs `-lsocket`, headers need `_QNX_SOURCE`

## Limitations

- Both targets are QEMU machines. Nothing here was run on a physical board.
- WASI sockets and `--native-lib` are compiled as upstream ships them but I
  have not tested them on QNX. WAMR's older pthread library (not the WASI
  threads one) is off.
- The LLVM JIT and Fast JIT are off. AOT covers the native code path.
- `wasmrm` serves one device per process on a single request thread and
  implements `read` and `write` only. While a guest is spinning, other
  clients wait until the deadline ends the call. It logs to stderr, runs as
  root and creates the device with mode 0666; it is a demonstration of the
  mechanism and has not been hardened for production.
- The deadline stops interpreted guests, and AOT guests that were built as
  described in [docs/RESMGR.md](docs/RESMGR.md). If a guest cannot be
  stopped (AOT code without the checks, or a blocking host call), `wasmrm`
  exits one more deadline later so that its clients are released with an
  error.
- Not sent upstream yet. [docs/UPSTREAMING.md](docs/UPSTREAMING.md) has the
  plan and what has been checked against WAMR's `main` branch.

## License

Apache License 2.0 with LLVM exception, the same as WAMR. See `LICENSE` and
`NOTICE`. The repository contains no QNX code; you need your own QNX SDP 8.0
license to build it.
