# wamr-qnx

**WebAssembly on QNX 8.0, and a resource manager whose device logic is a `.wasm` module.**

A vendor's parser bug should not take the device down.

![The same GPS parser as native code and as a wasm guest, each watched by a client that opened its device once](docs/img/side-by-side.gif)

<sub>A QNX 8.0 target. The same GPS parser runs twice: as native code in an
ordinary resource manager (upper row) and as a `.wasm` guest of `wasmrm`
(lower row). Each row is a client that opened its device once and keeps
reading. The recording is from the [demo video](https://youtu.be/drPSMZWI5AM),
sped up.</sub>

[Demo video](https://youtu.be/drPSMZWI5AM) ·
[Codelab](docs/CODELAB.md) ·
[wasmrm design](docs/RESMGR.md) ·
[Porting notes](docs/PORTING_NOTES.md) ·
[Running the tests](docs/TESTING.md)

| | |
| --- | --- |
| Targets | QNX OS 8.0 on x86_64 and aarch64le (QEMU machines) |
| Runtime | [WAMR](https://github.com/bytecodealliance/wasm-micro-runtime) 2.4.6, interpreter and ahead-of-time compiled code |
| WASI test suite | 66 of 69 pass on each target, in both modes |
| `wasmrm` checks | 22 of 22 and 52 of 52 on each target |
| Guests | C and Rust examples, prebuilt in `prebuilt/` |
| License | Apache-2.0 WITH LLVM-exception |

## Contents

- [The problem](#the-problem)
- [What wasmrm changes](#what-wasmrm-changes)
- [What is in this project](#what-is-in-this-project)
- [What it looks like](#what-it-looks-like)
- [Status](#status)
- [Repository layout](#repository-layout)
- [Build](#build)
- [Run](#run)
- [Test results](#test-results)
- [What QNX needed](#what-qnx-needed)
- [Limitations](#limitations)
- [License](#license)

## The problem

A QNX system is put together from parts written by different parties: the
integrator, a board vendor, the maker of a sensor. The usual way to put such
a part behind a path is a resource manager, and a resource manager that
wraps somebody else's parser inherits that parser's bugs:

- When the parser loops in a single-threaded resource manager, every client
  of the device waits with it.
- Ending the process frees them, but it also invalidates every descriptor
  they hold, so each client needs its own recovery code.
- The part runs with the resource manager's privileges. Abilities and a
  security policy can narrow the whole process, not one library inside it.
- A fix is a new native binary per architecture, and a restart.

QNX already keeps one process from damaging another. That protects the rest
of the system from the device; it does not keep the device itself available.

## What wasmrm changes

This project moves the vendor's part out of native code. `wasmrm` is a QNX
resource manager whose device logic is a WebAssembly module:

| | Native part inside the resource manager | The same part as a `.wasm` guest of `wasmrm` |
| --- | --- | --- |
| The part never returns | Clients stay blocked until someone ends the process | The call ends at its deadline, the client gets `ETIMEDOUT` (ahead-of-time compiled guests need the stop checks, see [Limitations](#limitations)) |
| The part faults | The process dies and open descriptors go with it | The client gets `EIO`, a fresh instance takes over, descriptors stay valid |
| Its state after a fault | Gone with the process | The copy from the last good call is put back |
| What the part can reach | Whatever the process can | Its own memory, the bytes of the request and the WASI calls the host grants (no files unless `--dir` is given) |
| Shipping a fix | New binary per architecture, restart | One file for every architecture, `SIGHUP`, clients stay connected, state is carried over |

### Why a real-time OS

The time limit rests on QNX scheduling. The thread that runs the guest
inherits the priority of the client it serves. A timer pulse wakes a
watchdog thread at a fixed `SCHED_FIFO` priority (64 by default, `-p`),
which has to be above the clients. Then a spinning guest is stopped at its
deadline even on one CPU with the client running above the server's own
priority (the "priority" case in `tests/test_wasmrm.sh`).

### What it costs

- The guest is not native code and cannot touch hardware, so this is for
  the logic behind a device (parsing, filtering, conversion), not for the
  code that talks to the chip.
- State survives a restart only if the guest declares it (one plain data
  object, `RM_STATE` in `resmgr/guest/wasm_resmgr.h`).
- A wrong write that stays inside the guest's own memory is not caught; it
  can only corrupt the guest. In case the saved state itself is what makes
  the guest fault, it is dropped after three faults in a row (which also
  drops a good state after three bad inputs in a row with no successful
  call in between).

## What is in this project

To run WebAssembly on QNX at all, the project first ports the
[WebAssembly Micro Runtime](https://github.com/bytecodealliance/wasm-micro-runtime)
(WAMR 2.4.6) to QNX OS 8.0. When I looked through the ports in
[qnx-ports/build-files](https://github.com/qnx-ports/build-files) (December
2026) I did not find a WebAssembly runtime.

- **Port.** `iwasm` runs WASI modules on QNX 8.0 x86_64 and aarch64le
  targets, with the interpreter and as ahead-of-time compiled native code.
  Of the 72 tests in the official WASI test suite, 3 are skipped by the
  upstream expectations for WAMR and 66 of the other 69 pass on each target.
  WASI threads work.
- **wasmrm.** The timeout, fault, state and update rows of the table above,
  checked on both targets by two scripts that run on the target (22 and 52
  checks).
- **Upstream.** I am not the only one porting WAMR: a pull request by
  another contributor that adds a QNX platform is open upstream
  ([#5200](https://github.com/bytecodealliance/wasm-micro-runtime/pull/5200)).
  This port was written independently of it. I have not opened a second
  pull request for the same files; [docs/UPSTREAMING.md](docs/UPSTREAMING.md)
  lists what this port does differently and how I plan to offer those
  parts. Measured on WAMR `main` with the same targets and test suite,
  #5200 passes 64 of 69 tests and this port 66 of 69; the difference is the
  trailing slash errno, and `patches/upstream/` has it as a 42 line patch on
  top of #5200 that brings #5200 to 66 of 69 as well
  ([comparison](tests/results/upstream-5200-comparison.txt)). That patch is
  open upstream as
  [#5282](https://github.com/wasm-micro-runtime/wasm-micro-runtime/pull/5282).

## What it looks like

The session below is from a QNX 8.0 target. The guest is the parser a GPS
receiver's vendor might ship: clients write NMEA sentences to
`/dev/wasm/gps` and read back the last position fix. Version 1
(`resmgr/guest/gps_v1.c`) has two bugs of the kind such a parser really has.

One client opens the device and keeps it open for the whole session.

**1. A valid sentence**

```
# cp gps_v1.wasm gps.wasm
# ./wasmrm -t 200 /dev/wasm/gps gps.wasm &
wasmrm: loaded gps.wasm (107688 bytes, bytecode), I/O buffer 4096 bytes
wasmrm: serving /dev/wasm/gps (pid 162914325), deadline 200 ms per guest call
# exec 3>/dev/wasm/gps
# echo '$GPGGA,123519,3513.992,N,12904.866,E,1,08,0.9,12.3,M,,M,,*60' >&3; cat /dev/wasm/gps
fix=1 lat=35.23320 lon=129.08110 sats=8 sentences=1
```

**2. The parser loops**

Line noise puts a letter into a number. The parser loops for ever on it. A
QNX timer sends a pulse to a watchdog thread, the guest is stopped and the
client gets `ETIMEDOUT`. The fresh instance gets the state of the last good
call, so the last fix is still there. (The write goes through `cat` because
the shell's `echo` does not print the error.)

```
# echo '$GPGGA,123520,35x3.992,N,12904.866,E,1,08,0.9,12.3,M,,M,,*23' | cat >&3
wasmrm: guest missed the 200 ms deadline in rm_write(), stopped
wasmrm: guest restarted (fault #1), device stays up
wasmrm: state of the last good call put back (56 bytes)
cat: xwrite: Connection timed out
# cat /dev/wasm/gps
fix=1 lat=35.23320 lon=129.08110 sats=8 sentences=1
```

**3. The parser writes through a bad index**

A corrupt satellite count, which the parser uses as an array index. The
write lands outside the guest's memory, the runtime traps it, the client
gets `EIO`. The next sentence on the same descriptor is parsed as usual:

```
# echo '$GPGGA,123521,3513.992,N,12904.866,E,1,9999999,0.9,12.3,M,,M,,*5A' | cat >&3
wasmrm: guest trapped in rm_write(): Exception: out of bounds memory access
wasmrm: guest restarted (fault #2), device stays up
wasmrm: state of the last good call put back (56 bytes)
cat: xwrite: Input/output error
# echo '$GPGGA,123522,3514.010,N,12904.901,E,1,09,0.8,14.1,M,,M,,*68' >&3; cat /dev/wasm/gps
fix=1 lat=35.23350 lon=129.08168 sats=9 sentences=2
```

**4. The fix goes in while the device is in use**

The vendor ships a fix (`resmgr/guest/gps_v2.c`). It is one file, the same
for x86_64 and aarch64le, and it goes into the running device. Version 2
declares version 1's state with two fields appended, so the host hands the
state over:

```
# cp gps_v2.wasm gps.wasm; slay -s SIGHUP wasmrm
wasmrm: loaded gps.wasm (108342 bytes, bytecode), I/O buffer 4096 bytes
wasmrm: state carried over to the new module (56 bytes)
# echo '$GPGGA,123520,35x3.992,N,12904.866,E,1,08,0.9,12.3,M,,M,,*23' | cat >&3
cat: xwrite: Invalid argument
# echo '$GPGGA,123522,3514.010,N,12904.901,E,1,09,0.8,14.1,M,,M,,*68' >&3; cat /dev/wasm/gps
v2 fix=1 lat=35.23350 lon=129.08168 alt=14.1 sats=9 sentences=3 rejected=1
```

**5. What the server saw**

The descriptor opened with `exec 3>` at the top was never reopened and the
server process is still the one started at the top. Its view of what
happened is a second path, readable with `cat`:

```
# cat /dev/wasm/gps.info
module     gps.wasm (bytecode, 108342 bytes)
state      running
buffer     4096 bytes
deadline   200 ms
calls      14
traps      1
timeouts   1
instances  4
loads      2
restores   3
last_fault rm_write: Exception: out of bounds memory access
```

`sh test_gps.sh` runs this scenario as 22 checks on the target.

### Side by side with native code

The left column of the table in [What wasmrm changes](#what-wasmrm-changes)
can be run too. `nativerm`
(`resmgr/native/nativerm.c`) is an ordinary single-threaded resource manager
with the same version 1 parser compiled into it as native code. `devmon`
(`tools/devmon.c`) plays the client: it opens each device once, keeps
reading on that descriptor, and draws one status row per device above the
shell. It never reopens a device.

```
# ./nativerm /dev/native/gps &
# cp gps_v1.wasm gps.wasm; ./wasmrm -t 200 /dev/wasm/gps gps.wasm &
# ./devmon /dev/native/gps /dev/wasm/gps &
```

Send both devices the sentence with the letter in it (to the native one in
the background, because that `echo` never returns):

```
 /dev/native/gps   NO REPLY   5.1 s   (this client opened the device once)
 /dev/wasm/gps        UP      fix=1 lat=35.23320 lon=129.08110 sats=8 sentences=1
```

The native server is inside the parser's loop, and its client waits with
it. After `slay -9 nativerm` and a restart the row reads
`DEAD FD: Bad file descriptor`: the new server is up, but this client's
descriptor belonged to the old one. The `wasmrm` row stays `UP` through the
loop, the bad index and the update to version 2. This is the recording at
the top of this page and the first scene of the video.

### A guest in Rust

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

Rows 3 to 8 were run on the target named in row 2.

| | x86_64 | aarch64le |
| --- | --- | --- |
| Builds with QNX SDP 8.0 (`qcc` 12.2.0) | yes | yes |
| Target | QNX 8.0 in QEMU (`mkqnximage`, x86pc) | QNX 8.0 in QEMU (`mkqnximage`, QEMU_virt) |
| WASI test suite, interpreter | 66 of 69 pass | 66 of 69 pass |
| WASI test suite, AOT | 66 of 69 pass | 66 of 69 pass |
| Memory and stack overflow traps (signal based) | work | work |
| WASI threads (`examples/threads`) | work, interpreter and AOT | work, interpreter and AOT |
| `wasmrm`, GPS parser scenario (`tests/test_gps.sh`) | 22 of 22 pass | 22 of 22 pass |
| `wasmrm`, general cases (`tests/test_wasmrm.sh`) | 52 of 52 pass | 52 of 52 pass |

The same three tests fail on both architectures. They check nanosecond file
timestamps; see [Test results](#test-results). I had no physical board, so
both targets are QEMU machines.

## Repository layout

| Path | What it is |
| --- | --- |
| `port/` | QNX platform layer for WAMR and the `iwasm` build for QNX (new files) |
| `patches/` | The changes QNX needed in WAMR's shared POSIX code (one patch, about 150 added lines) |
| `resmgr/` | `wasmrm`, the resource manager host, and example guests in C and Rust; `resmgr/native/nativerm.c` is the native comparison case |
| `tools/` | `devmon`, the client monitor used in the side by side demo |
| `examples/` | Small WASI programs: hello, sandbox escape attempts, traps, threads, a `--native-lib` library, a socket echo pair |
| `tests/` | Runner for the official WASI test suite over ssh, the two `wasmrm` test scripts, result files, and the native probes used to pin down QNX behaviour |
| `scripts/` | Build, QEMU and test helpers |
| `docs/` | [Porting notes](docs/PORTING_NOTES.md), [wasmrm design](docs/RESMGR.md), [codelab](docs/CODELAB.md), [how to run the tests](docs/TESTING.md), [upstreaming plan](docs/UPSTREAMING.md) |
| `prebuilt/` | The example `.wasm` modules, `libqnxinfo.so` for both architectures, and `.aot` builds of five of them (hello, oob, recurse, stats, threads) for both architectures, so everything on this page runs without installing wasi-sdk, Rust or wamrc |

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
`patches/` and builds these programs into `build/<arch>/`:

- `iwasm`, the command line runtime
- `wasmrm`, the resource manager host
- `nativerm` and `devmon`, the native comparison case and the client
  monitor for the [side by side demo](#side-by-side-with-native-code)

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
scp -O -P 2222 build/x86_64/iwasm build/x86_64/wasmrm build/x86_64/nativerm \
    build/x86_64/devmon prebuilt/*.wasm prebuilt/x86_64/*.aot tests/*.sh \
    root@localhost:/data/demo/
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

### Native libraries and sockets

`iwasm --native-lib` loads a QNX shared object that gives modules extra host
functions. `examples/native-lib/qnxinfo.c` exports one, `qnx_uname()`, and
`nativeapp.wasm` calls it. Without the library the import stays unlinked:

```
# ./iwasm nativeapp.wasm
Exception: failed to call unlinked import function (env, qnx_uname)
# ./iwasm --native-lib=./libqnxinfo.so nativeapp.wasm
native library says: QNX 8.0.0 x86pc
```

Sockets go through WAMR's socket extension (`lib-socket`). A module may only
use addresses granted with `--addr-pool`; without it `connect` is refused:

```
# ./iwasm echo_client.wasm
connect: Permission denied
# ./iwasm --addr-pool=127.0.0.1/32 echo_server.wasm > server.out &
# ./iwasm --addr-pool=127.0.0.1/32 echo_client.wasm
client: got back "hello over a QNX socket"
# cat server.out
server: listening on 127.0.0.1:5599
server: received "hello over a QNX socket"
server: echoed 23 bytes, done
```

The library is prebuilt in `prebuilt/<arch>/libqnxinfo.so`; to build it:
`qcc -Vgcc_ntox86_64 -shared -fPIC -O2 -I <WAMR>/core/iwasm/include -o
libqnxinfo.so examples/native-lib/qnxinfo.c`. The modules are built with
wasi-sdk (`--target=wasm32-wasip1`), the socket ones together with
`core/iwasm/libraries/lib-socket/src/wasi/wasi_socket_ext.c` and its `inc`
directory. Both targets give the same results:
`tests/results/native-lib-and-sockets-<arch>.txt`.

### wasmrm

The session in [What it looks like](#what-it-looks-like) can be typed in as
it is. Two test
scripts check the behaviour without a person watching. They use their own
paths (`/dev/wasm/t_gps`, `/dev/wasm/t_stats`) and stop only the servers
they started; the `slay` is there to end the one from your own session
first. `test_gps.sh` is that GPS scenario;
`test_wasmrm.sh` covers the general cases with a small statistics guest
(`resmgr/guest/stats.c`).

```
# exec 3>&-; slay wasmrm
# sh test_gps.sh
ok 1 - v1: a valid sentence gives a fix
ok 2 - v1: a letter in a number hangs the parser; the client gets ETIMEDOUT
...
# pass 22, fail 0
# sh test_wasmrm.sh
ok 1 - bytecode: /dev/wasm/t_stats is a character device
ok 2 - bytecode: /dev/wasm/t_stats.info exists
ok 3 - bytecode: empty device reads count=0
...
# pass 52, fail 0
```

`test_wasmrm.sh` also covers what the session does not show: a rejected
reload, the same cases against the AOT build of the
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

Per-test results and the output of both `wasmrm` test scripts for both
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
- WAMR's older pthread library (not the WASI threads one) is off. WASI
  sockets were run over the loopback interface only (see
  [Native libraries and sockets](#native-libraries-and-sockets)).
- The LLVM JIT and Fast JIT are off. AOT covers the native code path.
- `wasmrm` serves one device per process on a single request thread and
  implements `read` and `write` only. While a guest is spinning, other
  clients wait until the deadline ends the call. It logs to stderr and runs
  as root; the device's permissions and owner are set with `-m` and `-u`
  (default 0666, root). It is a demonstration of the mechanism and has not
  been hardened for production.
- The deadline stops interpreted guests, and AOT guests that were built as
  described in [docs/RESMGR.md](docs/RESMGR.md). If a guest cannot be
  stopped (AOT code without the checks, or a blocking host call), `wasmrm`
  exits one more deadline later so that its clients are released with an
  error.
- Not sent upstream: an open pull request by someone else already covers
  the platform. [docs/UPSTREAMING.md](docs/UPSTREAMING.md) has the plan and
  what has been checked against WAMR's `main` branch.

## License

Apache License 2.0 with LLVM exception, the same as WAMR. See `LICENSE` and
`NOTICE`. The repository contains no QNX code; you need your own QNX SDP 8.0
license to build it.
