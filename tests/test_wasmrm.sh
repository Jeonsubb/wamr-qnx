#!/bin/sh
# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Functional test for wasmrm. Runs ON the QNX target, in a directory that
# holds wasmrm, stats.wasm and stats_v2.wasm. stats.aot (ahead-of-time case)
# and crc32.wasm (Rust guest) are tested too if they are there:
#
#   cd /data/demo && sh test_wasmrm.sh
#
# Prints one "ok" / "not ok" line per check and exits non-zero if any failed.
# It needs the shell, cat, cp, rm, grep, on and sleep, and it must be the
# only user of /dev/wasm/t_stats. It stops only the wasmrm processes it
# started itself.

DEV=/dev/wasm/t_stats
INFO=$DEV.info
LOG=./test_wasmrm.log
pass=0
fail=0

ok() { pass=$((pass + 1)); echo "ok $((pass + fail)) - $1"; }
notok() { fail=$((fail + 1)); echo "not ok $((pass + fail)) - $1"; [ -n "$2" ] && echo "#   got: $2"; }
# check DESCRIPTION ACTUAL EXPECTED
check() { if [ "$2" = "$3" ]; then ok "$1"; else notok "$1" "$2"; fi; }
# info KEY -> value of that line in the .info node
info() { while read -r key value; do [ "$key" = "$1" ] && echo "$value"; done < $INFO; }
# put TEXT: write to the device, print the shell's exit status
put() { (echo "$1" > $DEV) 2>/dev/null; echo $?; }
# put_err TEXT: write to the device through cat and print cat's error text,
# which names the errno the client got ("cat: xwrite: Input/output error")
# If the host never answers (a deadline that does not fire), a guard ends the
# host after 15 seconds so that the check fails instead of hanging. The guard
# is removed with SIGKILL: this shell holds back SIGTERM while it waits for
# its sleep, and would go on to kill a later server.
put_err() {
    (sleep 15; kill -9 $WPID) </dev/null >/dev/null 2>&1 &
    guard=$!
    echo "$1" | cat 2>&1 > $DEV
    kill -9 $guard 2>/dev/null
}
# log_pid: pid from the last "serving PATH (pid N)" line of the log
log_pid() {
    pid=
    while read -r line; do
        case "$line" in
            *"serving "*"(pid "*) line=${line#*\(pid }; pid=${line%%\)*} ;;
        esac
    done < $LOG
    echo $pid
}
# errno_is DESCRIPTION TEXT PATTERN: writing TEXT fails with that error
errno_is() {
    e=$(put_err "$2")
    case "$e" in
        *"$3"*) ok "$1" ;;
        *) notok "$1" "$e" ;;
    esac
}

rm_start() { # start MODULE [options]
    module=$1; shift
    cp "$module" t_dev.wasm
    ./wasmrm "$@" $DEV t_dev.wasm 2>>$LOG &
    WPID=$!
    n=0
    while [ ! -e $DEV ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n + 1)); done
}
rm_stop() {
    kill $WPID 2>/dev/null
    n=0
    while [ -e $DEV ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n + 1)); done
}

run_suite() { # run_suite LABEL MODULE
    L=$1
    rm_start "$2" -t 300

    [ -c $DEV ] && ok "$L: $DEV is a character device" || notok "$L: $DEV is a character device"
    [ -f $INFO ] && ok "$L: $INFO exists" || notok "$L: $INFO exists"
    check "$L: empty device reads count=0" "$(cat $DEV)" "count=0"

    check "$L: write of numbers succeeds" "$(put '21.5 22.1 23.4')" 0
    check "$L: read reports the statistics" "$(cat $DEV)" \
        "count=3 min=21.50 max=23.40 mean=22.333"

    check "$L: bad input is refused by the guest" "$(put 'abc')" 1
    errno_is "$L: the guest's -EINVAL reaches the client as EINVAL" abc "Invalid argument"
    check "$L: a refused write is not a trap" "$(info traps)" 0

    # A guest trap: EIO for the client, new instance, same pathname
    errno_is "$L: wild pointer write gives the client EIO" crash "Input/output error"
    check "$L: trap is counted" "$(info traps)" 1
    check "$L: instance was replaced after the trap" "$(info instances)" 2
    check "$L: device still serves, with fresh state" "$(cat $DEV)" "count=0"

    # A guest that never returns: ETIMEDOUT, new instance, same pathname
    errno_is "$L: endless loop gives the client ETIMEDOUT" spin "timed out"
    check "$L: timeout is counted" "$(info timeouts)" 1
    check "$L: instance was replaced after the timeout" "$(info instances)" 3
    case "$(info last_fault)" in
        *rm_write*300*) ok "$L: the info node names the last fault" ;;
        *) notok "$L: the info node names the last fault" "$(info last_fault)" ;;
    esac
    check "$L: device still serves after the timeout" "$(put 5; cat $DEV)" \
        "0
count=1 min=5.00 max=5.00 mean=5.000"
    check "$L: traps and timeouts are counted separately" "$(info traps)" 1

    # One descriptor held open across a guest restart
    exec 3>$DEV
    echo 1 >&3
    (echo crash >&3) 2>/dev/null
    echo 2 >&3
    r=$?
    exec 3>&-
    check "$L: a held-open descriptor works after a restart" "$r $(cat $DEV)" \
        "0 count=1 min=2.00 max=2.00 mean=2.000"

    check "$L: the info node is read-only" "$( (echo x > $INFO) 2>/dev/null; echo $?)" 1
    rm_stop
    [ ! -e $DEV ] && [ ! -e $INFO ] && ok "$L: both pathnames are gone after SIGTERM" || notok "$L: both pathnames are gone after SIGTERM"
}

: > $LOG
if [ -e $DEV ]; then
    echo "Bail out! $DEV exists: another wasmrm is serving it"
    exit 2
fi

run_suite bytecode stats.wasm
[ -f stats.aot ] && run_suite aot stats.aot

# Live update: replace the module file, SIGHUP, same pathname
L=reload
rm_start stats.wasm -t 300
put '1 2 3' >/dev/null
cp stats_v2.wasm t_dev.wasm
kill -HUP $WPID
sleep 1
put '1 2 3' >/dev/null
case "$(cat $DEV)" in
    v2*stddev*) ok "$L: SIGHUP swaps in the new module" ;;
    *) notok "$L: SIGHUP swaps in the new module" "$(cat $DEV)" ;;
esac
check "$L: load is counted" "$(info loads)" 2
echo "this is not a wasm module" > t_dev.wasm
kill -HUP $WPID
sleep 1
if grep "reload failed" $LOG >/dev/null 2>&1; then
    ok "$L: a broken module file is rejected"
else
    notok "$L: a broken module file is rejected"
fi
case "$(cat $DEV)" in
    v2*) ok "$L: the old module keeps serving" ;;
    *) notok "$L: the old module keeps serving" "$(cat $DEV)" ;;
esac
check "$L: failed load is not counted" "$(info loads)" 2
rm_stop

# Deadline pressure: one CPU, the client above the server's base priority
L=priority
cp stats.wasm t_dev.wasm
on -C 0 ./wasmrm -t 300 $DEV t_dev.wasm 2>>$LOG &
n=0
while [ ! -e $DEV ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n + 1)); done
WPID=$(log_pid) # started through "on", so $! is not the server
(sleep 15; kill -9 $WPID) </dev/null >/dev/null 2>&1 &
guard=$!
e=$(on -C 0 -p 40 sh -c "echo spin | cat 2>&1 > $DEV")
kill -9 $guard 2>/dev/null
case "$e" in
    *"timed out"*) ok "$L: deadline holds on one CPU with the client at priority 40" ;;
    *) notok "$L: deadline holds on one CPU with the client at priority 40" "$e" ;;
esac
check "$L: device serves afterwards" "$(cat $DEV)" "count=0"
rm_stop
[ ! -e $DEV ] && ok "$L: server found by its logged pid and stopped" || notok "$L: server found by its logged pid and stopped" "pid '$WPID'"

# A guest written in Rust (resmgr/guest-rust), if it was copied over as well
if [ -f crc32.wasm ]; then
    L=rust
    rm_start crc32.wasm
    printf 123456789 > $DEV
    check "$L: CRC-32 of the standard check string" "$(cat $DEV)" "crc32=cbf43926 bytes=9"
    printf reset > $DEV
    check "$L: reset" "$(cat $DEV)" "crc32=00000000 bytes=0"
    rm_stop
fi

rm -f t_dev.wasm
echo "1..$((pass + fail))"
echo "# pass $pass, fail $fail"
[ $fail -eq 0 ]
