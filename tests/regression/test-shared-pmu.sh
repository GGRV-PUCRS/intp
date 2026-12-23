#!/bin/bash
# SPDX-License-Identifier: MIT
#
# test-shared-pmu.sh -- membw_est reads the same while other profilers count
# on the same CPU.
#
# The PMU has room for a few events at a time. When more are open the kernel
# makes them take turns, and each one counts for a part of the time only.
# Through 0.11.0 intp took that part for the whole: with four intps on one
# load, each read a third of its misses.
#
# Requires root and a PMU (77 = skipped without one): wired as the opt-in
# 'live' meson suite. The binary comes from $1 or INTP_BIN.

set -eu

BIN=${1:-${INTP_BIN:-./build/src/cli/intp}}

if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'meson compile' first"
    exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (perf_event needs privileges)"
    exit 1
fi
if ! "$BIN" --engine=stable -f jsonl -i 200ms -d 200ms 2>/dev/null |
    grep -q 'system\.interference\.llcmr'; then
    echo "SKIP: no cache counters on this host (no PMU?)"
    exit 77
fi

dir=$(mktemp -d)
data=$(mktemp -p /dev/shm)
load=""

cleanup() {
    [ -z "$load" ] || kill "$load" 2>/dev/null || true
    wait 2>/dev/null || true
    rm -f "$data" "$dir"/*
    rmdir "$dir"
}
trap cleanup EXIT

# Read more than an L3 holds, over and over, on one CPU. Not with cat, which
# copies nothing where it uses splice().
head -c 256M /dev/zero > "$data"
cpu=$(taskset -cp $$ | sed 's/.*: //; s/[,-].*//')
taskset -c "$cpu" bash -c \
    "while :; do dd if='$data' of=/dev/null bs=1M 2> /dev/null; done" &
load=$!
sleep 1

# measure N: the lowest and the highest mean that N intps read at once
measure() {
    pids=""
    for i in $(seq "$1"); do
        "$BIN" --engine=stable --experimental --portable-metrics -p "$load" \
            -i 1s -d 4s > "$dir/$i" 2>/dev/null &
        pids="$pids $!"
    done
    # shellcheck disable=SC2086
    wait $pids
    for i in $(seq "$1"); do
        grep -oE '"system.portable.membw_est":[0-9.e+-]+' "$dir/$i" |
            cut -d: -f2 | awk '{ s += $1 } END { print NR ? s / NR : 0 }'
    done | sort -g | sed -n '1p;$p' | paste -sd' '
}

read -r a _ <<< "$(measure 1)"
read -r low high <<< "$(measure 4)"
read -r b _ <<< "$(measure 1)"
echo "membw_est: $a and $b bytes/s alone, $low to $high with four at once"

# The load itself may change a little in between.
if ! awk -v a="$a" -v b="$b" -v low="$low" -v high="$high" 'BEGIN {
        min = a < b ? a : b; max = a < b ? b : a
        exit !(min > 0 && low > 0.7 * min && high < 1.4 * max) }'; then
    echo "FAIL: membw_est changes when the PMU is shared"
    exit 1
fi
echo "OK"
