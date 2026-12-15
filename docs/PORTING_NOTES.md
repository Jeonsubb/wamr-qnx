# Porting a POSIX runtime to QNX 8.0: what actually differed

WAMR already has a POSIX platform layer shared by Linux, macOS, the BSDs and
others. QNX is POSIX too, so the first build was mostly a matter of adding a
platform directory and a toolchain file. The interesting part came after it
compiled. This is the list of things that needed work, in the order I hit
them, with the symptom, the cause and the fix. It is written so that the next
person porting a Linux-first C project to QNX 8.0 can skim it for their own
symptom.

Everything here was observed on QNX SDP 8.0 (`qcc` 12.2.0) and a QNX 8.0
x86_64 image made by `mkqnximage`, running in QEMU. The small C programs in
`tests/probes/` are the ones I used to check each behaviour outside the
runtime.

## 0. Toolchain file

`port/product-mini/platforms/qnx/qnx.toolchain.cmake` is all CMake needs:

```cmake
set (CMAKE_SYSTEM_NAME QNX)
set (CMAKE_C_COMPILER qcc)
set (CMAKE_C_COMPILER_TARGET gcc_ntox86_64)   # or gcc_ntoaarch64le
set (CMAKE_SYSROOT $ENV{QNX_TARGET})
```

Two details cost time:

- CMake runs `try_compile` in a fresh process that re-reads the toolchain file
  without your `-D` options. If the file depends on a variable such as
  `QNX_ARCH`, list it in `CMAKE_TRY_COMPILE_PLATFORM_VARIABLES`, otherwise the
  compiler check silently builds for the default architecture.
- Socket functions live in `libsocket`, so the link line needs `-lsocket`.
  Math functions are in `libm` as usual.

Several declarations (`dircntl`, the `dirent_extra` macros and others) are
only visible with `_QNX_SOURCE` defined. The platform cmake file adds
`-D_QNX_SOURCE` for the whole runtime.

## 1. No `preadv` / `pwritev`

Symptom: undefined references at link time.

QNX 8.0 libc has `readv`/`writev` and `pread`/`pwrite`, not the combined
calls. WAMR already carries a fallback that loops over the iovec with
`pread`/`pwrite`. The fix is one line: do not define
`CONFIG_HAS_PREADV`/`CONFIG_HAS_PWRITEV` on QNX.

## 2. `struct dirent` has no `d_type`

Symptom: compile error in `os_readdir`, which maps `d_type` to the WASI file
type.

The obvious fix is an `fstatat` per directory entry. On QNX that is one more
message to the filesystem for every name. There is a better way: a directory
stream can be told to attach stat data to each entry.

```c
int flags = dircntl(dir, D_GETFLAG);
dircntl(dir, D_SETFLAG, flags | D_FLAG_STAT);
...
for (extra = _DEXTRA_FIRST(dent); _DEXTRA_VALID(extra, dent);
     extra = _DEXTRA_NEXT(extra)) {
    if (extra->d_type == _DTYPE_LSTAT) {
        mode = ((struct dirent_extra_stat *)extra)->d_stat.st_mode;
        ...
```

Two things to know:

- There are two record types. `_DTYPE_LSTAT` describes the entry itself,
  `_DTYPE_STAT` the target if the entry is a symbolic link. A directory
  listing has to report a symbolic link as a link, so the port uses the
  first one.
- A resource manager may ignore the request. The port falls back to
  `fstatat(dirfd, name, AT_SYMLINK_NOFOLLOW)` when no extra record is there.

## 3. No `pthread_getattr_np`

Symptom: compile error in `os_thread_get_stack_boundary`. The runtime needs
the lowest address of the current thread's stack to detect native stack
overflow before it happens.

QNX keeps this in the thread local storage block of every thread:

```c
#include <sys/storage.h>
struct _thread_local_storage *tls = __tls();
uint8_t *lowest = tls->__stackaddr;
size_t size = tls->__stacksize;
size_t guard = tls->__guardsize;
```

`tests/probes/guardprobe.c` recurses until it faults and prints the fault
address. On the main thread of the test image the fault lands just below
`__stackaddr`, so `[__stackaddr, __stackaddr + __stacksize)` is usable stack
and the kernel's guard page sits under it. The port still adds `__guardsize`
on top, which gives up one page for margin.

## 4. No `MAP_32BIT`, and mappings land above 4 GB

Symptom: `iwasm hello.aot` fails with

```
AOT module load failed: relocation truncated to fit R_X86_64_32S failed.
```

On x86_64, wamrc emits code that addresses its data with 32 bit absolute
relocations, and the loader asks for memory below 2 GB with `MAP_32BIT`. QNX
does not define that flag, and without a hint anonymous mappings on the
test image are placed far above 4 GB (`tests/probes/mmapprobe.c` prints
addresses like `0x16eb5a7000`).

The same probe shows that a hint address below 2 GB is honoured when the range
is free. WAMR already has a "try hints from 1 MB upwards" loop for RISC-V 64,
which has the same problem, so the patch enables that loop for QNX x86_64.
The loop is enabled for x86_64 only; I had no aarch64 target to run AOT code
on.

## 5. `mprotect()` with length zero fails

Symptom: two AssemblyScript tests fail with

```
WASM module instantiate failed: allocate linear memory failed
```

but only when hardware bound checks are enabled. These modules declare a
memory with zero pages. The runtime reserves the address range and then
commits the initial size with `mprotect(addr, 0, PROT_READ | PROT_WRITE)`. On
QNX that call returns -1 with `ENOMEM` (also in `mmapprobe.c`), while the
runtime expects it to be a no-op. The patch returns success for a zero length
in `os_mprotect`.

This one is easy to miss because C and Rust programs always have at least one
page of memory.

## 6. Trailing slash errno in `linkat` / `symlinkat`

Symptom: `path_link` and `path_symlink_trailing_slashes` from the Rust suite
fail with `expected errno NOENT; got NOTDIR`.

Creating `name/` where `name` does not exist reports `ENOTDIR` on QNX. Both
answers can be defended, but WASI programs are written against the other one.
The patch checks, only on that error path, whether the name without the slash
exists and reports `ENOENT` if it does not.

## 7. Signal based traps work

WAMR normally catches out-of-bounds memory access without checking every
load and store: it reserves 8 GB of inaccessible address space per linear
memory, installs a `SIGSEGV` handler on an alternate signal stack and turns
the fault into a trap. Native stack overflow is caught the same way with
protected pages at the low end of the thread stack.

I first disabled this on QNX to be safe. That was the wrong default: wamrc
leaves out explicit bound checks for 64 bit targets unless asked, so an AOT
module built with default options had no protection on a runtime built
without the signal handler. After testing each piece (`sigaltstack`,
`mprotect` inside the thread stack, `longjmp` out of the handler, 8 GB
`PROT_NONE` reservations) the mechanism is enabled by default, and the full
test suite and the trap examples pass with it.

If you want software checks only, build with
`IWASM_CMAKE_ARGS="-DWAMR_DISABLE_HW_BOUND_CHECK=1"` and compile AOT files
with `wamrc --bounds-checks=1 --stack-bounds-checks=1`.

## 8. File timestamps come back in whole seconds

Symptom: three Rust tests that set a file time with a nanosecond part read
back a value rounded down to the second.

`tests/probes/tsprobe.c` calls `futimens` and `fstat` directly and shows the
same thing on `/data` (qnx6) and `/dev/shmem` of the test image. Nothing in
the runtime can change what the filesystem stores, so these three are listed
as known differences instead of being patched around.

## 9. Things that bit the test setup, not the port

- wamrc is a cross compiler here. Without `--target`/`--cpu` it targets the
  CPU of the build machine, which may have instructions the target lacks.
  `--cpu` alone is rejected (`target isn't specified for cpu`); pass both.
- My first test script used a `( sleep 60; kill ... ) &` watchdog per test.
  In the target's shell the `sleep` child outlived the subshell and the script
  ended up waiting for it. The runner now polls once a second instead.
- A test that is supposed to overflow the stack needs a recursion the
  optimizer cannot turn into a loop. Mine was turned into one by wamrc and
  looked like a hang in the runtime. `examples/traps/recurse.c` calls itself
  through a volatile function pointer for that reason.

## Size of the port

- `port/`: three platform files (about 200 lines) plus the iwasm CMake file
  and the toolchain file.
- `patches/`: one patch against three files of WAMR's shared POSIX layer.
  Every change is inside `#if defined(__QNX__)` or a feature test, so other
  platforms compile the same code as before.
