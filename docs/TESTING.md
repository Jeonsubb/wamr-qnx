# Running the WASI test suite on a QNX target

The runner needs Python 3 and ssh access to the target. It has two modes:
`local` runs `iwasm` on the machine you are on (used for the Linux baseline),
`ssh` copies the suites to the target and runs every test there.

## 1. Get the tests

The prebuilt test binaries live on a separate branch of the upstream
repository:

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

```sh
WAMRC=/path/to/wamrc sh scripts/aot-compile-tests.sh wasi-testsuite/tests aot-tests
```

then the same runner command with `--aot-root aot-tests` added. The runner
copies the `.aot` files next to the `.wasm` files and runs those instead.

## 5. Regression run on Linux

Build WAMR for Linux from the same patched tree
(`build/wasm-micro-runtime/product-mini/platforms/linux`) and run with
`--mode local --iwasm /path/to/linux/iwasm`. This is the check that the patch
does not change behaviour on other platforms.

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
Build them with `qcc -Vgcc_ntox86_64 -o probe probe.c` and run them on the
target:

| Probe | Shows |
| --- | --- |
| `mmapprobe.c` | where anonymous mappings land, that low hint addresses are honoured, 8 GB `PROT_NONE` reservations, `mprotect` with length zero |
| `tsprobe.c` | timestamp granularity of a filesystem (`./tsprobe /path/file`) |
| `guardprobe.c` | stack bounds from `__tls()` and `SIGSEGV` delivery on an alternate stack |
