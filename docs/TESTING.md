# Running the tests on a QNX target

There are two sets: the official WASI test suite for the runtime (sections 1
to 5) and a script for `wasmrm` (section 6).

The runner needs Python 3 and ssh access to the target. It has two modes:
`local` runs `iwasm` on the machine you are on (used for the Linux baseline),
`ssh` copies the suites to the target and runs the tests there.

## 1. Get the tests

The prebuilt test binaries live on a separate branch of the upstream
repository. Clone it into the top of this repository; the commands below
assume that:

```sh
git clone --branch prod/testsuite-base https://github.com/WebAssembly/wasi-testsuite.git
```

The results in `tests/results/` were produced with commit `de056c60`.

## 2. Boot a target

```sh
mkdir ~/qnx-image && cd ~/qnx-image
mkqnximage --type=qemu --arch=x86_64 --hostname=qnx-wamr \
           --data-size=900 --data-inodes=40000 --build
sh /path/to/wamr-qnx/scripts/run-qemu.sh
```

The bigger `/data` partition is for the test files. ssh is forwarded to
`localhost:2222` (user `root`, password `root` on a default image).

For aarch64le:

```sh
mkdir ~/qnx-image-a64 && cd ~/qnx-image-a64
mkqnximage --type=qemu --arch=aarch64le --hostname=qnx-wamr-a64 \
           --data-size=900 --data-inodes=40000 --build
sh /path/to/wamr-qnx/scripts/run-qemu.sh aarch64le
```

If `mkqnximage` reports `startup-qemu-virt` or `devb-virtio` as missing,
install the packages `com.qnx.qnx800.target.qemuvirt` and
`com.qnx.qnx800.target.driver.virtio.devb` with QNX Software Center first.
Everything below is the same for both architectures apart from the build
directory and the wamrc target (`--target=aarch64v8`).

## 3. Interpreter run

```sh
scp -O -P 2222 build/x86_64/iwasm root@localhost:/data/iwasm

python3 tests/run_wasi_testsuite.py \
    --suite-root wasi-testsuite/tests \
    --mode ssh \
    --ssh "ssh -p 2222 root@localhost" \
    --scp "scp -O -P 2222" --scp-target root@localhost \
    --iwasm /data/iwasm \
    --expectations wasi-testsuite/expectations/wamr/linux.toml \
    --report qnx-interp.json --label "QNX 8.0 x86_64, interpreter"
```

Use `sshpass` or an ssh key so the runner is not asked for a password on every
command. Expected output:

```
QNX 8.0 x86_64, interpreter: 72 tests, 66 passed, 3 failed, 3 skipped (upstream expectation)
  c                14/14  passed
  rust             42/45  passed
  assemblyscript   10/10  passed
  FAIL rust/fd_filestat_set: ...
  FAIL rust/path_filestat: ...
  FAIL rust/symlink_filestat: ...
```

## 4. AOT run

Compile the tests with wamrc 2.4.6, the version of the runtime. For
aarch64le add `--target=aarch64v8` at the end of this command:

```sh
WAMRC=/path/to/wamrc sh scripts/aot-compile-tests.sh wasi-testsuite/tests aot-tests
```

Then run the same runner command with `--aot-root aot-tests` added. The
runner copies the `.aot` files next to the `.wasm` files and runs those
instead.

## 5. Regression run on Linux

Build WAMR for Linux from the same patched tree
(`build/wasm-micro-runtime/product-mini/platforms/linux`) and run with
`--mode local --iwasm /path/to/linux/iwasm`. This is the check that the patch
does not change behaviour on other platforms.

## 6. wasmrm

Two scripts run on the target itself. `tests/test_gps.sh` is the scenario
from the top of the README as 17 checks: one client keeps the device open
while the vendor's parser (`gps_v1.wasm`) hangs on one malformed sentence,
faults on another and is replaced by the fixed version (`gps_v2.wasm`). It
needs `wasmrm` and those two modules next to it and ends with
`# pass 17, fail 0`.

`tests/test_wasmrm.sh` covers the general cases. Copy it next to the
binaries and modules, plus the AOT build of the example guest
(`prebuilt/<arch>/stats.aot`, made with
`wamrc --target=x86_64 --cpu=x86-64-v2 --enable-multi-thread`):

```sh
ssh -p 2222 root@localhost mkdir -p /data/demo
scp -O -P 2222 build/x86_64/wasmrm prebuilt/stats.wasm prebuilt/stats_v2.wasm \
    prebuilt/crc32.wasm prebuilt/x86_64/stats.aot tests/test_wasmrm.sh \
    root@localhost:/data/demo/
ssh -p 2222 root@localhost "cd /data/demo && sh test_wasmrm.sh"
```

It prints one line per check and ends with `# pass 52, fail 0`. What it
covers, each for the bytecode module and for the AOT module:

- the two pathnames and their types
- read, write, and the guest's own error reaching the client as `EINVAL`
- a trap: `EIO` for the client, the counters, a fresh instance
- an endless loop: `ETIMEDOUT`, the counters, `last_fault`
- a descriptor held open across a guest restart
- the `.info` node refusing writes, and both paths gone after `SIGTERM`

and once each: live reload with `SIGHUP`, a broken module file being
rejected, the deadline with the server bound to one CPU and the client at
priority 40, and the Rust guest.

The AOT cases are skipped when `stats.aot` is not in the directory, and the
Rust case when `crc32.wasm` is not; the last line then reports fewer checks.
A check that waits for the deadline has a 15 second guard, so a watchdog
that never fires shows up as `not ok`, not as a hang.

The WASI threads example is a plain run: `./iwasm threads.wasm` (and
`threads.aot`, compiled with `--enable-multi-thread`) must print
`mutex_sum=400000 atomic_sum=400000`.

## How a test is judged

Each test is a `.wasm` file with an optional `.json` next to it that gives
arguments, environment variables, a directory to expose and the expected exit
code and stdout. A test passes when the exit code matches (0 if none is
given) and, if stdout is specified, it matches exactly. Tests named in the
upstream expectations file with `action = "skip"` are not run and are counted
separately. A test that runs longer than 60 seconds is killed and counted as
failed.

## Probes

`tests/probes/` holds the native programs referred to in the porting notes.
Build one with, for example,
`qcc -Vgcc_ntox86_64 -o tsprobe tests/probes/tsprobe.c` (`-Vgcc_ntoaarch64le`
for aarch64le), copy it to the target and run it there:

| Probe | Shows |
| --- | --- |
| `mmapprobe.c` | where anonymous mappings land, that low hint addresses are honoured, 8 GB `PROT_NONE` reservations, `mprotect` with length zero |
| `belowprobe.c` | that `MAP_BELOW` returns memory under the given limit without a hint loop |
| `tsprobe.c` | timestamp granularity of a filesystem (`./tsprobe /path/file`) |
| `guardprobe.c` | stack bounds from `__tls()` and `SIGSEGV` delivery on an alternate stack |
