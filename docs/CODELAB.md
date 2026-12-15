# Codelab: a QNX resource manager in WebAssembly

You will run a WebAssembly module as a QNX device, break it on purpose in two
ways, watch the device survive, and replace the module while it is in use.
Then you will write your own.

Most of the time goes into the first build and the first boot.

You need: a Linux host with QNX SDP 8.0 (the free non-commercial licence is
enough), QEMU, git, CMake and an ssh client. Every step runs with nothing
else, because the example modules are in `prebuilt/`. Extra tools are needed
only to build your own:
[wasi-sdk](https://github.com/WebAssembly/wasi-sdk/releases) for the guest in
step 6, `wamrc` 2.4.6 from the
[WAMR release page](https://github.com/bytecodealliance/wasm-micro-runtime/releases)
to repeat the compile in step 7, a Rust toolchain to rebuild the guest in
step 8. Apart from the image build in step 2, host commands
are run from the top of the repository, which the text assumes is
`~/wamr-qnx`.

The output shown was copied from a QNX 8.0 x86_64 QEMU target; process ids
and dates will differ on yours. On an aarch64le target the steps are the
same with `aarch64le` in place of `x86_64` (and `--target=aarch64v8` for
wamrc).

## 1. Build the runtime and the host

```sh
source ~/qnx800/qnxsdp-env.sh
cd ~
git clone https://github.com/Jeonsubb/wamr-qnx.git
cd wamr-qnx
sh scripts/build.sh x86_64
```

This fetches WAMR 2.4.6, adds the QNX port and builds
`build/x86_64/iwasm` (the runtime as a command) and `build/x86_64/wasmrm`
(the resource manager host).

What to notice: `wasmrm` is an ordinary resource manager. Open
`resmgr/wasmrm.c` and find `main()`. `dispatch_create`, `resmgr_attach` and
the `dispatch_block`/`dispatch_handler` loop are the same calls you would
write for any device. The difference is in `io_read` and `io_write`, which
call into a WebAssembly instance instead of touching hardware.

## 2. Boot a target and copy the files

```sh
mkdir ~/qnx-image && cd ~/qnx-image
mkqnximage --type=qemu --arch=x86_64 --hostname=qnx-wamr \
           --data-size=900 --data-inodes=40000 --build
sh ~/wamr-qnx/scripts/run-qemu.sh          # leave this running
```

In a second terminal:

```sh
cd ~/wamr-qnx
ssh -p 2222 root@localhost mkdir -p /data/demo        # password: root
scp -O -P 2222 build/x86_64/iwasm build/x86_64/wasmrm build/x86_64/nativerm \
    build/x86_64/devmon prebuilt/*.wasm prebuilt/x86_64/*.aot tests/*.sh \
    root@localhost:/data/demo/
ssh -p 2222 root@localhost
```

The rest happens in that ssh session, in `/data/demo`.

## 3. Start a device

```
# cd /data/demo
# cp stats.wasm dev.wasm
# ./wasmrm -t 200 /dev/wasm/stats dev.wasm &
wasmrm: loaded dev.wasm (136275 bytes, bytecode), I/O buffer 4096 bytes
wasmrm: serving /dev/wasm/stats (pid 107380759), deadline 200 ms per guest call
# ls -l /dev/wasm
total 0
crw-rw-rw-  1 root root 0,   1 2026-12-15 14:41 stats
-r--r--r--  1 root root      0 2026-12-15 14:41 stats.info
# echo "21.5 22.1 23.4" > /dev/wasm/stats
# cat /dev/wasm/stats
count=3 min=21.50 max=23.40 mean=22.333
```

What happened: `echo` opened the path, the process manager pointed it at
`wasmrm`, and the `write` arrived there as an `_IO_WRITE` message. The host
copied the bytes into the module's memory and called its `rm_write`
function. `cat` did the same with `_IO_READ` and `rm_read`. The source of
the module is `resmgr/guest/stats.c`.

## 4. Break it

The example guest has two deliberate bugs. First a write through a wild
pointer:

```
# echo crash | cat > /dev/wasm/stats
wasmrm: guest trapped in rm_write(): Exception: out of bounds memory access
wasmrm: guest restarted (fault #1), device stays up
cat: xwrite: Input/output error
# cat /dev/wasm/stats
count=0
```

The write goes through `cat` so that you can see the error the client got:
the target's shell prints nothing when its own `echo` fails. In a native
resource manager that write would either corrupt the process or
kill it with `SIGSEGV`, and `/dev/wasm/stats` would disappear. Here the
address is outside the module's linear memory, the runtime turns the fault
into a trap, and the host starts a new instance. The count is back to zero
because the new instance starts from the module's initial state.

Then an endless loop:

```
# echo spin | cat > /dev/wasm/stats
wasmrm: guest missed the 200 ms deadline in rm_write(), stopped
wasmrm: guest restarted (fault #2), device stays up
cat: xwrite: Connection timed out
# echo 5 > /dev/wasm/stats; cat /dev/wasm/stats
count=1 min=5.00 max=5.00 mean=5.000
```

The `-t 200` option gave each guest call 200 ms. A QNX timer delivered a
pulse to a second thread in `wasmrm`, which asked the runtime to stop the
guest. Look at the two threads:

```
# pidin -p wasmrm
     pid tid name                         prio STATE          Blocked
107380759   1 ./wasmrm                      10r RECEIVE        2
107380759   2 ./wasmrm                      64f RECEIVE        1
```

Thread 1 is the message loop. Thread 2 is the watchdog, at a fixed priority
of 64. It has to be higher than the clients, because thread 1 runs at the
priority of whichever client it is serving.

The host keeps score in a second path. Read it now, or after the next step,
where it looks like this:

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
restores   0
last_fault rm_write: no return within 200 ms
```

## 5. Update it while it runs

```
# cp stats_v2.wasm dev.wasm
# slay -s SIGHUP wasmrm
wasmrm: loaded dev.wasm (136348 bytes, bytecode), I/O buffer 4096 bytes
# echo "1 2 3 4" > /dev/wasm/stats
# cat /dev/wasm/stats
v2 count=4 min=1.00 max=4.00 mean=2.500 stddev=1.118 last=4.00
```

The path never went away, and a client that had it open would not have
noticed more than a reset of the statistics. If the new file had been
broken, `wasmrm` would have kept the old module.

## 6. Write your own guest

Start from the smallest guest, `resmgr/guest/hello_dev.c`:

```c
#include "wasm_resmgr.h"

static const char text[] = "hello from wasm\n";

int32_t rm_read(int64_t offset, int32_t max)
{
    return rm_reply(offset, max, text, sizeof(text) - 1);
}

int32_t rm_write(int64_t offset, int32_t len)
{
    return len; /* accept and ignore */
}
```

The contract is four exported functions. The header supplies two of them,
`rm_buf` and `rm_buf_size`, which tell the host where the I/O buffer `rm_io`
is. You write the other two:

- `rm_read(offset, max)`: put up to `max` bytes for file position `offset`
  into the buffer `rm_io` and return how many. Return 0 at the end, otherwise
  `cat` never stops.
- `rm_write(offset, len)`: `rm_io` holds `len` bytes from the client. Return
  how many you consumed, or a negative errno such as `-EINVAL`.

Change the text, or make `rm_write` remember what was written and `rm_read`
return it in upper case. Then build it on the host, in a terminal at the top
of the repository, and copy it over:

```sh
$WASI_SDK_PATH/bin/clang --target=wasm32-wasip1-threads -pthread -O2 \
    -mexec-model=reactor -Wl,--max-memory=4194304 \
    -o hello_dev.wasm resmgr/guest/hello_dev.c
scp -O -P 2222 hello_dev.wasm root@localhost:/data/demo/
```

Without wasi-sdk, skip the build: the unmodified `hello_dev.wasm` from
`prebuilt/` is already on the target.

On the target:

```
# slay wasmrm
# ./wasmrm /dev/wasm/hello hello_dev.wasm &
wasmrm: loaded hello_dev.wasm (1774 bytes, bytecode), I/O buffer 4096 bytes
wasmrm: serving /dev/wasm/hello (pid 107626519), deadline 1000 ms per guest call
# cat /dev/wasm/hello
hello from wasm
```

`-mexec-model=reactor` makes a module without `main` whose exports the host
calls. The `-threads` target and `-pthread` look odd for a single threaded
module; they give it a shared memory, and that is what lets the deadline
stop it after ahead-of-time compilation ([RESMGR.md](RESMGR.md) has the
details).

## 7. The same guest as native code

`wamrc` compiles a module ahead of time into machine code for the target
CPU. `prebuilt/x86_64/stats.aot`, which you copied in step 2, was made like
this on the host:

```sh
wamrc --target=x86_64 --cpu=x86-64-v2 --enable-multi-thread \
    -o stats.aot prebuilt/stats.wasm
```

On the target, break it the same two ways:

```
# slay wasmrm
# ./wasmrm -t 200 /dev/wasm/stats stats.aot &
wasmrm: loaded stats.aot (53852 bytes, AOT), I/O buffer 4096 bytes
wasmrm: serving /dev/wasm/stats (pid 107536407), deadline 200 ms per guest call
# echo "1 2 3" > /dev/wasm/stats; cat /dev/wasm/stats
count=3 min=1.00 max=3.00 mean=2.000
# echo crash | cat > /dev/wasm/stats
wasmrm: guest trapped in rm_write(): Exception: out of bounds memory access
wasmrm: guest restarted (fault #1), device stays up
cat: xwrite: Input/output error
# echo spin | cat > /dev/wasm/stats
wasmrm: guest missed the 200 ms deadline in rm_write(), stopped
wasmrm: guest restarted (fault #2), device stays up
cat: xwrite: Connection timed out
# cat /dev/wasm/stats
count=0
```

The first log line says `AOT`: the guest is running as machine code, and
both faults are still contained.

## 8. A guest in Rust

`resmgr/guest-rust/src/lib.rs` is the same contract in Rust: a device that
returns the CRC-32 of what was written to it. It is `no_std`, compiles to
5 KB and imports nothing. To build it on the host:

```sh
rustup target add wasm32-unknown-unknown
(cd resmgr/guest-rust && cargo build --release --target wasm32-unknown-unknown)
```

The result is `resmgr/guest-rust/target/wasm32-unknown-unknown/release/crc32dev.wasm`.
`prebuilt/crc32.wasm`, already on the target, is a copy of it:

```
# slay wasmrm
# ./wasmrm /dev/wasm/crc32 crc32.wasm &
wasmrm: loaded crc32.wasm (5215 bytes, bytecode), I/O buffer 4096 bytes
wasmrm: serving /dev/wasm/crc32 (pid 107667479), deadline 1000 ms per guest call
# printf 123456789 > /dev/wasm/crc32; cat /dev/wasm/crc32
crc32=cbf43926 bytes=9
```

`cbf43926` is the standard check value for CRC-32.

## 9. Check everything at once

The test script from step 2 repeats what you did by hand, and more, and
prints one line per check:

```
# slay wasmrm
# sh test_wasmrm.sh
ok 1 - bytecode: /dev/wasm/t_stats is a character device
ok 2 - bytecode: /dev/wasm/t_stats.info exists
ok 3 - bytecode: empty device reads count=0
...
# pass 52, fail 0
```

## Where to go next

- [RESMGR.md](RESMGR.md): the ABI, how the deadline works and where it does
  not, the limits of this version.
- [PORTING_NOTES.md](PORTING_NOTES.md): what it took to get the runtime
  itself onto QNX 8.0, written for the next person porting a Linux-first C
  project.
- Ideas: forward `devctl` to the guest; give a guest a directory with
  `--dir` so it can keep state across restarts; several devices in one
  process.
