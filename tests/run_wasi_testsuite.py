#!/usr/bin/env python3
# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Run the WebAssembly/wasi-testsuite (wasm32-wasip1) against iwasm.

Two modes:
  --mode local   run iwasm on this machine (used for the Linux baseline)
  --mode ssh     copy the suites to a QNX target and run the tests there

A test passes when the exit code matches (default 0) and, if the test's JSON
gives an expected stdout, stdout matches exactly. This is the same rule the
upstream wasi_test_runner applies to these "legacy" test configs.
"""
import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SUITES = ["c", "rust", "assemblyscript"]
TIMEOUT_S = 60


def load_tests(suite_root: Path, aot_root=None):
    tests = []
    for suite in SUITES:
        d = suite_root / suite / "testsuite" / "wasm32-wasip1"
        if not d.is_dir():
            continue
        for wasm in sorted(d.glob("*.wasm")):
            cfg = {}
            j = wasm.with_suffix(".json")
            if j.exists():
                cfg = json.loads(j.read_text())
            module, extra = wasm.name, None
            if aot_root:
                # run the precompiled <aot_root>/<suite>/<name>.aot instead
                extra = Path(aot_root) / suite / (wasm.stem + ".aot")
                module = extra.name
            tests.append({
                "suite": suite, "name": wasm.stem, "dir": d, "wasm": module, "aot": extra,
                "args": cfg.get("args", []), "env": cfg.get("env", {}),
                "root": cfg.get("root") or (cfg.get("dirs") or [None])[0],
                "exit_code": cfg.get("exit_code", 0), "stdout": cfg.get("stdout"),
            })
    return tests


def load_skips(path):
    """Tests upstream itself skips for WAMR (expectations/wamr/linux.toml)."""
    skips = set()
    if not path:
        return skips
    name = None
    for line in Path(path).read_text().splitlines():
        m = re.match(r'\s*name\s*=\s*"(.*)"', line)
        if m:
            name = m.group(1)
        if re.match(r'\s*action\s*=\s*"skip"', line) and name:
            skips.add(name)
    return skips


def iwasm_argv(iwasm, t, wasm_path, root_path):
    argv = list(iwasm)
    for k, v in t["env"].items():
        argv += ["--env=%s=%s" % (k, v)]
    if root_path:
        argv += ["--map-dir=/::%s" % root_path]
    return argv + [wasm_path] + list(t["args"])


def run_local(tests, iwasm):
    for t in tests:
        work = None
        if t["root"]:
            work = tempfile.mkdtemp(prefix="wasi-")
            shutil.copytree(t["dir"] / t["root"], work, dirs_exist_ok=True, symlinks=True)
        argv = iwasm_argv(iwasm, t, str(t["aot"] or (t["dir"] / t["wasm"])), work)
        try:
            p = subprocess.run(argv, capture_output=True, timeout=TIMEOUT_S)
            t["rc"], t["out"], t["err"] = p.returncode, p.stdout.decode(errors="replace"), p.stderr.decode(errors="replace")
        except subprocess.TimeoutExpired:
            t["rc"], t["out"], t["err"] = "timeout", "", ""
        if work:
            shutil.rmtree(work, ignore_errors=True)


def run_ssh(tests, iwasm, ssh, scp, scp_target, remote):
    def sh(cmd, **kw):
        return subprocess.run(ssh + [cmd], capture_output=True, **kw)

    sh("rm -rf %s; mkdir -p %s/res" % (remote, remote))
    suite_dirs = {}
    for t in tests:
        suite_dirs[t["suite"]] = t["dir"]
    for suite, d in suite_dirs.items():
        sh("mkdir -p %s/%s" % (remote, suite))
        # one tar stream per suite keeps symlinks inside fs-tests.dir intact
        tar = subprocess.Popen(["tar", "-C", str(d), "-cf", "-", "."], stdout=subprocess.PIPE)
        subprocess.run(ssh + ["tar -C %s/%s -xf -" % (remote, suite)], stdin=tar.stdout, check=True)
        tar.wait()
    aot_dirs = {t["suite"]: t["aot"].parent for t in tests if t["aot"]}
    for suite, d in aot_dirs.items():
        tar = subprocess.Popen(["tar", "-C", str(d), "-cf", "-", "."], stdout=subprocess.PIPE)
        subprocess.run(ssh + ["tar -C %s/%s -xf -" % (remote, suite)], stdin=tar.stdout, check=True)
        tar.wait()

    lines = ["#!/bin/sh", "W=%s" % remote]
    for i, t in enumerate(tests):
        sdir = "$W/%s" % t["suite"]
        root = None
        lines.append("rm -rf $W/work 2>/dev/null")
        if t["root"]:
            root = "%s/work" % remote
            lines.append("mkdir -p $W/work && cp -R %s/%s/. $W/work/ 2>/dev/null" % (sdir, t["root"]))
        argv = iwasm_argv(iwasm, t, "%s/%s/%s" % (remote, t["suite"], t["wasm"]), root)
        cmd = " ".join(shlex.quote(a) for a in argv)
        lines += [
            "%s > $W/res/%d.out 2> $W/res/%d.err &" % (cmd, i, i),
            "pid=$!",
            # watchdog: poll once a second so it ends with the test (QNX sh
            # does not take a sleeping child down with the subshell)
            "( n=0; while [ $n -lt %d ]; do sleep 1; kill -0 $pid 2>/dev/null || exit 0; n=$((n+1)); done; "
            "kill -9 $pid 2>/dev/null; echo timeout > $W/res/%d.to ) > /dev/null 2>&1 &" % (TIMEOUT_S, i),
            "wait $pid; rc=$?",
            "echo $rc > $W/res/%d.rc" % i,
        ]
    with tempfile.NamedTemporaryFile("w", suffix=".sh", delete=False) as f:
        f.write("\n".join(lines) + "\n")
        script = f.name
    subprocess.run(scp + [script, "%s:%s/run_all.sh" % (scp_target, remote)], check=True)
    r = sh("sh %s/run_all.sh" % remote)
    sys.stderr.write(r.stderr.decode(errors="replace")[-2000:])
    out = tempfile.mkdtemp(prefix="wasi-res-")
    tar = subprocess.Popen(ssh + ["tar -C %s/res -cf - ." % remote], stdout=subprocess.PIPE)
    # -m: the target's clock is not the host's; keep tar quiet about it
    subprocess.run(["tar", "-C", out, "-xmf", "-"], stdin=tar.stdout, check=True)
    tar.wait()
    for i, t in enumerate(tests):
        def rd(ext):
            p = Path(out) / ("%d.%s" % (i, ext))
            return p.read_bytes().decode(errors="replace") if p.exists() else ""
        rc = rd("rc").strip()
        t["rc"] = "timeout" if rd("to") else (int(rc) if rc.lstrip("-").isdigit() else "norun")
        t["out"], t["err"] = rd("out"), rd("err")
    shutil.rmtree(out, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--suite-root", required=True, help="wasi-testsuite/tests")
    ap.add_argument("--mode", choices=["local", "ssh"], default="local")
    ap.add_argument("--iwasm", default="iwasm", help="iwasm command (on the target in ssh mode)")
    ap.add_argument("--ssh", default="ssh root@qnx", help="ssh command prefix")
    ap.add_argument("--scp", default="scp", help="scp command prefix")
    ap.add_argument("--scp-target", default="root@qnx", help="user@host part for scp")
    ap.add_argument("--remote-dir", default="/data/wasi")
    ap.add_argument("--aot-root", help="run <aot-root>/<suite>/<name>.aot (built with wamrc) instead of the .wasm files")
    ap.add_argument("--expectations", help="upstream expectations toml (tests to skip)")
    ap.add_argument("--report", help="write a JSON report here")
    ap.add_argument("--label", default="")
    a = ap.parse_args()

    tests = load_tests(Path(a.suite_root), a.aot_root)
    skips = load_skips(a.expectations)
    todo = [t for t in tests if t["name"] not in skips]
    iwasm = shlex.split(a.iwasm)
    if a.mode == "local":
        run_local(todo, iwasm)
    else:
        run_ssh(todo, iwasm, shlex.split(a.ssh), shlex.split(a.scp), a.scp_target, a.remote_dir)

    rows, npass = [], 0
    for t in tests:
        if t["name"] in skips:
            status, why = "skip", "skipped upstream for WAMR"
        else:
            why = ""
            if t["rc"] != t["exit_code"]:
                why = "exit code %s, expected %s" % (t["rc"], t["exit_code"])
            elif t["stdout"] is not None and t["out"] != t["stdout"]:
                why = "stdout mismatch"
            status = "fail" if why else "pass"
            npass += status == "pass"
        rows.append({"suite": t["suite"], "name": t["name"], "status": status, "why": why,
                     "stderr": (t.get("err") or "")[-400:] if status == "fail" else ""})

    nskip = sum(r["status"] == "skip" for r in rows)
    nfail = len(rows) - npass - nskip
    print("%s: %d tests, %d passed, %d failed, %d skipped (upstream expectation)" % (a.label or a.mode, len(rows), npass, nfail, nskip))
    for s in SUITES:
        sr = [r for r in rows if r["suite"] == s]
        print("  %-15s %3d/%-3d passed" % (s, sum(r["status"] == "pass" for r in sr), sum(r["status"] != "skip" for r in sr)))
    for r in rows:
        if r["status"] == "fail":
            print("  FAIL %s/%s: %s | %s" % (r["suite"], r["name"], r["why"], r["stderr"].strip().replace("\n", " / ")[-200:]))
    if a.report:
        Path(a.report).write_text(json.dumps({"label": a.label, "total": len(rows), "passed": npass, "failed": nfail,
                                              "skipped": nskip, "tests": rows}, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
