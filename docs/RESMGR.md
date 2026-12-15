# wasmrm: resource managers in WebAssembly

## Why

A QNX resource manager is a user process, which already keeps a faulty driver
from taking the kernel down. It is still a native process: it has the
privileges it was started with, a wild pointer ends it, an endless loop hangs
its clients, and clients lose their file descriptors when it is restarted.

`wasmrm` splits a resource manager in two:

- The host (`resmgr/wasmrm.c`, about 1000 lines of C) registers the path,
  receives messages with the standard `dispatch`/`resmgr`/`iofunc` layers and
  replies to clients. It contains no device specific code.
- The guest is a WebAssembly module that turns bytes into bytes. It runs
  inside WAMR. What it can reach is its own memory, the WASI directories the
  host was told to pass in with `--dir` (none by default), and the host's
  stdout and stderr, where its `printf` output lands as a debug log. Its
  stdin is `/dev/null`.

The README shows this with a concrete case: a GPS receiver vendor's NMEA
parser with two bugs (`resmgr/guest/gps_v1.c`), a client that keeps the
device open through both, and the vendor's fix (`resmgr/guest/gps_v2.c`)
loaded into the running device. `tests/test_gps.sh` is that case as a test.

What that buys:

- A fault in the guest is a trap, not a crash. The host answers the client
  with `EIO`, discards the instance and starts a new one. (A fault here means
  an access outside the guest's memory, a stack overflow or an explicit
  trap. A wrong write that stays inside the guest's memory corrupts only the
  guest and is not noticed.)
- A guest call has a deadline. A guest that does not return is stopped and
  the client gets `ETIMEDOUT`.
- In both cases the pathname stays registered and open file descriptors keep
  working.
- The guest can be replaced at run time (`SIGHUP`) without clients reopening
  the device.
- The same `.wasm` file runs on x86_64 and aarch64le targets; the test
  script uses the same `stats.wasm` on both.
- The guest does not have to be written in C. `resmgr/guest-rust` is a Rust
  example.

A use I have in mind: a supplier ships the signal conditioning for a sensor
as a `.wasm` file. The integrator runs it behind `/dev/...` without giving it
any access to the rest of the system, and can update it without rebuilding
the native image.

## Compared with a native resource manager

QNX already has answers for a misbehaving driver: it is a separate process,
its abilities can be cut down with a security policy, and a supervisor can
restart it. `wasmrm` does not replace that. It changes what a failure looks
like from the client's side, and it is meant for small pieces of logic, not
for drivers that touch hardware.

| | Native resource manager | Guest under `wasmrm` |
| --- | --- | --- |
| Wild pointer write | Process dies with `SIGSEGV`, or memory is silently corrupted | Trap. Client gets `EIO`, instance is replaced |
| Endless loop | Clients stay blocked until something kills the process | Client gets `ETIMEDOUT` after the deadline |
| After the failure | Path disappears until a supervisor restarts the process; clients must reopen | Path and open descriptors stay valid; declared state is put back, the rest is reset |
| What the code can reach | Whatever the process may, as limited by its abilities and security policy | Its own memory and what the host passes in |
| Updating the logic | Replace the binary and restart the process | Replace the file and send `SIGHUP` |
| Hardware access, interrupts, `devctl`, `mmap` | Yes | No |
| How the code runs | Native code | Interpreter, or native code produced by wamrc; a bad memory access is a trap in both |

## Usage

```
wasmrm [-v] [-t MS] [-p PRIO] [-m MODE] [-u UID:GID] [--dir=DIR]... /dev/wasm/NAME MODULE
```

| Option | Meaning |
| --- | --- |
| `MODULE` | A `.wasm` file, or an `.aot` file produced by wamrc |
| `-t MS` | Deadline for one guest call in milliseconds. Default 1000. `0` turns the deadline off |
| `-p PRIO` | Priority of the watchdog thread. Default 64. It has to be above the priority of every client, see below |
| `-m MODE` | Permissions of the device, in octal. Default 0666. The `.info` path stays 0444 |
| `-u UID:GID` | Owner and group of the device. Default: the user running `wasmrm` |
| `--dir=DIR` | A directory the guest may open through WASI. May be given up to 8 times. Default: none |
| `-v` | Print the counters on exit |

`SIGHUP` reloads `MODULE` from disk; if the new file fails to load or start,
the running module is kept. `SIGTERM` or `SIGINT` detach the paths and exit.
The signal handler sends a pulse to the dispatch channel, so a signal is
acted on at once even when no client is talking to the device.

Like any resource manager it needs the privilege to attach to the pathname
space (the `PROCMGR_AID_PATHSPACE` ability), and the default watchdog
priority is above the range an unprivileged process may use. The examples run
it as root. It does not drop privileges after start-up; a production version
should.

### The `.info` node

Next to `/dev/wasm/NAME` the host registers `/dev/wasm/NAME.info`, a
read-only text file served by the host alone:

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

The text is one snapshot, taken when a read starts at offset 0 and shared by
all readers. `state` is `failed` when the guest could not be restarted after
a fault;
requests then fail with `EIO` until a `SIGHUP` loads a working module.
`instances` counts every instantiation, so it is `loads + traps + timeouts`
while restarts succeed.

## Guest ABI

The guest exports four functions. For C, `resmgr/guest/wasm_resmgr.h`
provides the first two and declares the others. Three more are optional and
come from the `RM_STATE` macro (see "State that survives a restart").

| Export | Meaning |
| --- | --- |
| `rm_buf() -> i32` | Address of an I/O buffer inside guest memory |
| `rm_buf_size() -> i32` | Size of that buffer |
| `rm_read(offset: i64, max: i32) -> i32` | Put up to `max` bytes for file position `offset` into the buffer. Return the count, 0 for end of file, or a negative errno |
| `rm_write(offset: i64, len: i32) -> i32` | The buffer holds `len` bytes from the client. Return how many were consumed, or a negative errno |

Either `rm_read` or `rm_write` may be missing; the corresponding call then
fails with `ENOTSUP`.

Errno values. A C guest returns `-EINVAL` from its own `<errno.h>`. That is
wasi-libc, where `EINVAL` is 28, and 28 is `ENOSPC` on QNX. The host
translates the WASI numbers a device can sensibly return (`guest_errno()` in
`wasmrm.c`) and turns anything else into `EIO`.

Data path:

- `write()`: the host copies the client's bytes with `resmgr_msgget` straight
  into the guest's buffer, then calls `rm_write`. A write larger than the
  buffer is answered as a short write and the client sends the rest.
- `read()`: the host calls `rm_read` and replies with an iovec that points
  into guest memory, so the data is copied once, by the kernel, into the
  client.

The host validates the buffer address after every instantiation and looks the
native pointer up again for every call, because growing the linear memory may
move it. An `rm_read` that returns more than was asked for is treated as
faulty and the client gets `EIO`; an `rm_write` that claims to have consumed
more than it was given is cut back to what it was given.

The smallest guest is `resmgr/guest/hello_dev.c`:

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
$WASI_SDK_PATH/bin/clang --target=wasm32-wasip1-threads -pthread -O2 \
    -mexec-model=reactor -Wl,--max-memory=4194304 \
    -o hello_dev.wasm resmgr/guest/hello_dev.c
```

The `-threads` target and `-pthread` are there for the deadline, not for
threads; the next section explains why. [CODELAB.md](CODELAB.md) walks
through writing, running, breaking and updating a guest.

## What happens on a trap

1. `wasm_runtime_call_wasm_a` returns false. The exception text (for example
   `out of bounds memory access`) is logged and kept as `last_fault`.
2. The exec env and the instance are destroyed. The loaded module is kept.
3. A new instance is created from the same module, so the guest starts from
   its initial state.
4. If the guest declared a state object, the copy taken after the last call
   that returned is put into the new instance (next section).
5. The client that triggered the trap gets `EIO`. Other clients notice
   nothing, or, for a guest without a state object, that its state was
   reset.

## State that survives a restart

A guest may declare one object as its state:

```c
static struct {
    double lat, lon;
    uint32_t have_fix, sats, sentences;
} st;
RM_STATE(st, 0x475053)
```

`RM_STATE` adds three exports: `rm_state`, `rm_state_size` and
`rm_state_id`. The host does the rest:

- After every guest call that returns, it copies the object out of guest
  memory.
- After a trap or a timeout, it copies that last good version into the fresh
  instance. Whatever the failed call did to the object is discarded with the
  old instance.
- After `SIGHUP`, the copy goes into the new module if that declares the
  same id and an object at least as large. A new version can therefore
  append fields, which keep their initial values. `gps_v2.c` does this with
  `gps_v1.c`'s state. With a different id or a smaller object, the new
  module starts empty.
- If the guest faults three times in a row with no good call in between, the
  saved copy is suspected of being the cause and is dropped; the guest then
  starts empty. The host cannot tell the cause, so three faults in a row
  from bad input drop a good state too. Any call that returns, a read
  included, resets the count.

The object has to be plain data, at most 64 KiB, with no pointers: it is
copied as bytes into an instance whose heap is new. A module whose state
object is empty, larger than that, or lacks one of the three exports is
refused at load. `restores` in the `.info` node counts how often a copy was
put back or carried over.

## The deadline

### Mechanism

- At start-up the host creates a private channel, a watchdog thread that
  waits on it with `MsgReceivePulse`, and one timer
  (`timer_create(CLOCK_MONOTONIC)`) whose event is a pulse to that channel.
- Before each guest call the request thread arms the timer as a one-shot for
  an absolute time; after the call it disarms it. Both happen under a mutex
  shared with the watchdog.
- When the pulse arrives, the watchdog checks under the mutex that a call is
  in progress and that its time is up, then calls `wasm_runtime_terminate()`
  on the instance. A pulse left over from a call that returned just as its
  timer fired fails the time check and is ignored.
- The runtime sets a flag that running WebAssembly code polls at every loop
  back-edge and function call. The guest call returns with an exception, the
  host replies `ETIMEDOUT` and replaces the instance, exactly as after a
  trap.
- The calls the host makes while starting an instance (`rm_buf`,
  `rm_buf_size`) are under the same deadline.

### Priorities

A resource manager thread runs at the priority of the client whose message it
is handling. A guest that spins on behalf of a priority 40 client spins at
priority 40, and on a single core a watchdog at the server's own priority
would never get the CPU. So:

- the watchdog thread is created with an explicit `SCHED_FIFO` priority (`-p`,
  default 64);
- its channel has `_NTO_CHF_FIXED_PRIORITY`, so receiving the pulse does not
  change that priority;
- the timer's pulse carries the same priority.

`tests/test_wasmrm.sh` has a case for this: the server is bound to one CPU
with `on -C 0`, the client runs at priority 40, and the write still comes
back with `ETIMEDOUT`. `pidin` shows the two threads:

```
# pidin -p wasmrm
     pid tid name                         prio STATE          Blocked
107380759   1 ./wasmrm                      10r RECEIVE        2
107380759   2 ./wasmrm                      64f RECEIVE        1
```

A client above the watchdog's priority defeats the deadline on a single
core. Choose `-p` accordingly.

### What can be stopped

| Guest | Stopped by the deadline |
| --- | --- |
| Bytecode (`.wasm`), interpreter | yes |
| AOT, module has a shared memory, compiled with `wamrc --enable-multi-thread` | yes |
| AOT, any other way | no |
| Any guest blocked inside a host call (for example a long `sleep()`, which is a WASI `poll_oneoff`) | no |

The AOT row is a property of WAMR 2.4.6: wamrc only emits the flag checks
when the module's memory is shared (`check_suspend_flags()` in
`core/iwasm/compilation/aot_emit_control.c`). Building the guest for
`wasm32-wasip1-threads` with `-pthread` gives it a shared memory; the guest
does not have to start a thread. `scripts/build-wasm.sh` builds the C guests
that way (the Rust guest has no shared memory and is shipped as bytecode
only), and the test script runs its trap and deadline cases against both
`stats.wasm` and `stats.aot`.

When the guest is still running one more deadline after the stop request,
`wasmrm` logs the reason and exits with status 3. That closes its channel,
so the blocked clients return with an error instead of staying reply-blocked,
and whatever supervises the process can start it again. I tried this with an
AOT guest compiled without `--enable-multi-thread`: the blocked `write`
failed with `ESRCH` and the paths were gone.

### Limits of the deadline

- It is a limit on elapsed time for one guest call, measured with
  `CLOCK_MONOTONIC`. It says nothing about worst case execution time, and a
  healthy guest that is kept off the CPU by higher priority threads for the
  whole deadline is stopped as well.
- A spinning guest holds one CPU at the client's priority until the deadline.
- A client can wait longer than one deadline: requests are served one at a
  time, so clients queued behind a spinning call wait for it first, and a
  guest that ignores the stop request runs for a second deadline before the
  process exits.
- The module's start function and `_initialize`, which run inside
  `wasm_runtime_instantiate`, are not covered.

### Alternatives I considered

- A signal to the request thread: there is no async-signal-safe way to unwind
  an interpreter that is in the middle of a guest call.
- Running each call on a worker thread and abandoning it on timeout: leaks a
  spinning thread per timeout.
- WAMR's instruction budget (`wasm_runtime_set_instruction_count_limit`):
  deterministic, which is attractive, but it counts instructions, not time,
  and is interpreter only. It would make a good second limit next to the
  timer.
- Revoking the guest's memory with `mprotect` from the watchdog so that the
  next access faults: stops AOT code without checks, but a host function that
  is touching guest memory at that moment would fault too.

## Limits of this version

- One device per process, one request thread. Requests are served one at a
  time, which also means the guest needs no locking. While one guest call
  runs, other clients wait.
- `read` and `write` only. `pread`/`pwrite` (messages with an offset
  attached) get `ENOSYS`. `devctl`, `select`/notify and `mmap` are not
  forwarded to the guest.
- Because there is one request thread, an unblock request from a client that
  was hit by a signal is only seen after the current guest call ends.
- Not hardened: it logs to stderr instead of slogger2, runs as root without
  dropping abilities after `resmgr_attach`. The device is created with mode
  0666 unless `-m` and `-u` say otherwise.
- State is kept across a guest restart and a reload only for the one object
  a guest declares with `RM_STATE`, and only in the host's memory: it does
  not survive a restart of `wasmrm` itself. A guest that needs that can be
  given a directory with `--dir` and use ordinary file I/O.
