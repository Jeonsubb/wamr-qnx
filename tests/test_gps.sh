#!/bin/sh
# Copyright (C) 2026 Donghun Jeon.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# The GPS parser scenario as a test. Runs ON the QNX target, in a directory
# that holds wasmrm, gps_v1.wasm and gps_v2.wasm:
#
#   cd /data/demo && sh test_gps.sh
#
# One client keeps /dev/wasm/t_gps open for writing from the first check to
# the last. In between, the vendor's parser hangs on one malformed sentence,
# faults on another, and is replaced by the fixed version. The checks are
# about what that client sees, including that the last position fix is
# still there after each restart and after the update.

DEV=/dev/wasm/t_gps
INFO=$DEV.info
LOG=./test_gps.log
pass=0
fail=0

GOOD1='$GPGGA,123519,3513.992,N,12904.866,E,1,08,0.9,12.3,M,,M,,*60'
GOOD2='$GPGGA,123522,3514.010,N,12904.901,E,1,09,0.8,14.1,M,,M,,*68'
LETTER='$GPGGA,123520,35x3.992,N,12904.866,E,1,08,0.9,12.3,M,,M,,*23'
HUGE='$GPGGA,123521,3513.992,N,12904.866,E,1,9999999,0.9,12.3,M,,M,,*5A'
BADSUM='$GPGGA,123519,3513.992,N,12904.866,E,1,08,0.9,12.3,M,,M,,*00'
NOFIX='$GPGGA,123523,,,,,0,00,99.99,,,,,,*4C'
RANGE='$GPGGA,123524,9513.992,N,12904.866,E,1,08,0.9,12.3,M,,M,,*64'

ok() { pass=$((pass + 1)); echo "ok $((pass + fail)) - $1"; }
notok() { fail=$((fail + 1)); echo "not ok $((pass + fail)) - $1"; [ -n "$2" ] && echo "#   got: $2"; }
check() { if [ "$2" = "$3" ]; then ok "$1"; else notok "$1" "$2"; fi; }
info() { while read -r key value; do [ "$key" = "$1" ] && echo "$value"; done < $INFO; }
# send TEXT: write through the descriptor the test holds open, print cat's
# error text. A guard ends the server if it never answers.
send() {
    (sleep 15; kill -9 $WPID) </dev/null >/dev/null 2>&1 &
    guard=$!
    echo "$1" | cat 2>&1 >&3
    kill -9 $guard 2>/dev/null
}
fails_with() { # DESCRIPTION TEXT PATTERN
    e=$(send "$2")
    case "$e" in
        *"$3"*) ok "$1" ;;
        *) notok "$1" "$e" ;;
    esac
}

: > $LOG
if [ -e $DEV ]; then
    echo "Bail out! $DEV exists: another wasmrm is serving it"
    exit 2
fi
cp gps_v1.wasm t_gps.wasm
./wasmrm -t 300 $DEV t_gps.wasm 2>>$LOG &
WPID=$!
n=0
while [ ! -e $DEV ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n + 1)); done

exec 3>$DEV

check "v1: a valid sentence gives a fix" "$(send "$GOOD1"; cat $DEV)" \
    "fix=1 lat=35.23320 lon=129.08110 sats=8 sentences=1"
fails_with "v1: a letter in a number hangs the parser; the client gets ETIMEDOUT" "$LETTER" "timed out"
check "v1: the hang was counted as a timeout" "$(info timeouts)" 1
check "v1: the last fix survived the restart" "$(cat $DEV)" \
    "fix=1 lat=35.23320 lon=129.08110 sats=8 sentences=1"
check "v1: same descriptor, next sentence is parsed" "$(send "$GOOD1"; cat $DEV)" \
    "fix=1 lat=35.23320 lon=129.08110 sats=8 sentences=2"
fails_with "v1: a huge satellite count faults the parser; the client gets EIO" "$HUGE" "Input/output error"
check "v1: the fault was counted as a trap" "$(info traps)" 1
check "v1: same descriptor, next sentence is parsed" "$(send "$GOOD2"; cat $DEV)" \
    "fix=1 lat=35.23350 lon=129.08168 sats=9 sentences=3"

cp gps_v2.wasm t_gps.wasm
kill -HUP $WPID
n=0
while [ "$(info loads)" != 2 ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n + 1)); done
check "v2: loaded into the running server" "$(info loads)" 2
check "v2: the last fix was carried over from v1" "$(cat $DEV)" \
    "v2 fix=1 lat=35.23350 lon=129.08168 alt=0.0 sats=9 sentences=3 rejected=0"

fails_with "v2: the letter is refused with EINVAL" "$LETTER" "Invalid argument"
fails_with "v2: the huge count is refused with EINVAL" "$HUGE" "Invalid argument"
fails_with "v2: a wrong checksum is refused with EINVAL" "$BADSUM" "Invalid argument"
fails_with "v2: a latitude of 95 degrees is refused with EINVAL" "$RANGE" "Invalid argument"
check "v2: a sentence without a fix is accepted" "$(send "$NOFIX"; cat $DEV)" \
    "v2 fix=0 sentences=4 rejected=4"
check "v2: no new faults" "$(info traps) $(info timeouts)" "1 1"
check "v2: same descriptor as at the start, valid sentence gives a fix" "$(send "$GOOD2"; cat $DEV)" \
    "v2 fix=1 lat=35.23350 lon=129.08168 alt=14.1 sats=9 sentences=5 rejected=4"
check "state was put back twice and carried over once" "$(info restores)" 3
check "the server process was never restarted" "$(grep -c 'serving ' $LOG)" 1

exec 3>&-
kill $WPID 2>/dev/null
n=0
while [ -e $DEV ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n + 1)); done
[ ! -e $DEV ] && ok "pathname is gone after SIGTERM" || notok "pathname is gone after SIGTERM"

# Saved state that may itself be the cause: after three faults with no good
# call in between, the host drops it and the guest starts empty.
cp gps_v1.wasm t_gps.wasm
./wasmrm -t 300 $DEV t_gps.wasm 2>>$LOG &
WPID=$!
n=0
while [ ! -e $DEV ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n + 1)); done
exec 3>$DEV
send "$GOOD1" >/dev/null
send "$HUGE" >/dev/null
send "$HUGE" >/dev/null
check "two faults in a row: the state is still put back" "$(info restores) $(cat $DEV)" \
    "2 fix=1 lat=35.23320 lon=129.08110 sats=8 sentences=1"
send "$HUGE" >/dev/null
send "$HUGE" >/dev/null
send "$HUGE" >/dev/null
check "three faults in a row: the state is dropped" "$(info restores) $(cat $DEV)" \
    "4 fix=0 sentences=0"
exec 3>&-
kill $WPID 2>/dev/null
n=0
while [ -e $DEV ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n + 1)); done

rm -f t_gps.wasm
echo "1..$((pass + fail))"
echo "# pass $pass, fail $fail"
[ $fail -eq 0 ]
