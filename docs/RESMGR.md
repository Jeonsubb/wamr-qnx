# wasmrm: resource managers in WebAssembly

## Why

A QNX resource manager is a user process, which already keeps a faulty driver
from taking the kernel down. It is still a native process: it has the
privileges it was started with, a wild pointer ends it, and clients lose their
file descriptors when it is restarted.

`wasmrm` splits a resource manager in two:

- The host (`resmgr/wasmrm.c`, about 450 lines of C) registers the path,
  receives messages with the standard `dispatch`/`resmgr`/`iofunc` layers and
  replies to clients. It contains no device specific code.
- The guest is a WebAssembly module that turns bytes into bytes. It runs
  inside WAMR and can reach nothing except its own memory and whatever WASI
  directories the host was told to pass in with `--dir` (none by default).

What that buys:

- A fault in the guest is a trap, not a crash. The host answers the client
  with `EIO`, discards the instance and starts a new one. The pathname stays
  registered and open file descriptors keep working.
- The guest can be replaced at run time (`SIGHUP`) without clients reopening
  the device.
- The same `.wasm` file runs on x86_64 and aarch64le targets, and can be
  developed and unit tested on a desktop with any WebAssembly runtime.
- The guest can be written in any language that compiles to WebAssembly.

## Usage

```
wasmrm [-v] [--dir=DIR]... /dev/wasm/NAME MODULE
```

`MODULE` is a `.wasm` file or an `.aot` file produced by wamrc. `-v` prints
call and trap counters on exit. `SIGHUP` reloads `MODULE` from disk; if the
new file fails to load or start, the running module is kept. `SIGTERM` or
`SIGINT` detach the path and exit.

Like any resource manager it needs the privilege to attach to the pathname
space; the examples run it as root.

## Guest ABI

The guest exports four functions. `resmgr/guest/wasm_resmgr.h` provides the
first two and declares the others.

| Export | Meaning |
| --- | --- |
| `rm_buf() -> i32` | Address of an I/O buffer inside guest memory |
| `rm_buf_size() -> i32` | Size of that buffer |
| `rm_read(offset: i64, max: i32) -> i32` | Put up to `max` bytes for file position `offset` into the buffer. Return the count, 0 for end of file, or a negative errno |
| `rm_write(offset: i64, len: i32) -> i32` | The buffer holds `len` bytes from the client. Return how many were consumed, or a negative errno |

Either `rm_read` or `rm_write` may be missing; the corresponding call then
fails with `ENOTSUP`.

Data path:

- `write()`: the host copies the client's bytes with `resmgr_msgget` straight
  into the guest's buffer, then calls `rm_write`. A write larger than the
  buffer is answered as a short write and the client sends the rest.
- `read()`: the host calls `rm_read` and replies with an iovec that points
  into guest memory, so the data is copied once, by the kernel, into the
  client.

The host validates the buffer address after every instantiation and looks the
native pointer up again for every call, because growing the linear memory may
move it. A guest that returns a count larger than what was asked for is
treated as faulty and the client gets `EIO`.

A minimal guest:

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

Built as a WASI reactor (a module without `main` whose exports are called by
the host):

```sh
$WASI_SDK_PATH/bin/clang --target=wasm32-wasip1 -O2 -mexec-model=reactor \
    -o hello_dev.wasm hello_dev.c
```

## What happens on a trap

1. `wasm_runtime_call_wasm_a` returns false. The exception text (for example
   `out of bounds memory access`) is logged.
2. The exec env and the instance are destroyed. The loaded module is kept.
3. A new instance is created from the same module, so the guest starts from
   its initial state.
4. The client that triggered the trap gets `EIO`. Other clients notice
   nothing except that the guest's state was reset.

If the new instance cannot be created, requests fail with `EIO` until a
`SIGHUP` loads a working module. The host itself keeps running in every case.

## Limits of this version

- One path per process, one thread. Requests are served one at a time, which
  also means the guest needs no locking.
- `read` and `write` only. `devctl`, `select`/notify and `mmap` are not
  forwarded to the guest.
- The guest keeps its state in memory; a trap or a reload resets it. A guest
  that needs to keep state across restarts can be given a directory with
  `--dir` and use ordinary file I/O.
- A guest that loops forever blocks the device. The interpreter can be
  interrupted from another thread (`wasm_runtime_terminate`); a watchdog built
  on that, driven by a QNX timer pulse, is the next thing I would add.
