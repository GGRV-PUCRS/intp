#!/bin/bash
# SPDX-License-Identifier: MIT
#
# test-held-up.sh -- a value is the mean over the time that it covers, also
# when intp itself was held up in between.
#
# A steady load runs while intp samples it. intp is then stopped for several
# intervals and continued: the next sample covers all of them. Through 0.11.0
# their sum was divided by one interval, so cpu read several times too high.
#
# Requires root (77 = skipped when the target's cgroup cannot be made): wired
# as the opt-in 'live' meson suite. The binary comes from $1 or INTP_BIN.

set -eu

BIN=${1:-${INTP_BIN:-./build/src/cli/intp}}

if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'meson compile' first"
    exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (cgroups and BPF need privileges)"
    exit 1
fi

cg=/sys/fs/cgroup/intp-held-up-$$
if ! mkdir "$cg" 2>/dev/null; then
    echo "SKIP: cannot create $cg"
    exit 77
fi
out=$(mktemp)
load="" intp=""

cleanup() {
    [ -z "$intp" ] || kill -KILL "$intp" 2>/dev/null || true
    [ -z "$load" ] || kill "$load" 2>/dev/null || true
    wait 2>/dev/null || true
    rmdir "$cg" 2>/dev/null || true
    rm -f "$out"
}
trap cleanup EXIT

# One CPU's worth of load: 1/N of the host for cpu, which never comes near
# its ceiling on a host with more than a few CPUs.
(echo 0 > "$cg/cgroup.procs"; while :; do :; done) &
load=$!
sleep 1

# Run intp, stop it for 1.5 s after 2 s, and compare the first sample after
# that with the mean of those before it.
held_up() {
    name=$1
    shift
    "$BIN" "$@" --cgroup "$cg" -i 250ms -d 5s > "$out" 2>/dev/null &
    intp=$!
    sleep 2
    before=$(grep -c . "$out" || true)
    kill -STOP "$intp"
    sleep 1.5
    kill -CONT "$intp"
    wait "$intp" || true
    intp=""

    awk -v n="$before" -v name="$name" '
        {
            v = ""
            if (match($0, /"system.interference.cpu":[0-9.e+-]+/))
                v = substr($0, RSTART + 26, RLENGTH - 26)
            if (NR <= n) { sum += v; next }
            # The sample that was being written when intp stopped can be
            # the first of these, so take the highest of two.
            if (NR <= n + 2 && v + 0 > after) after = v + 0
        }
        END {
            mean = n ? sum / n : 0
            printf "%s: cpu %.4f before, %.4f after\n", name, mean, after
            if (n < 4 || mean <= 0 || NR < n + 2) exit 2
            exit !(after < 1.5 * mean && after > 0.5 * mean)
        }' "$out"
}

rc=0
held_up "stable" --engine=stable || rc=1
if "$BIN" --probe > /dev/null 2>&1; then
    held_up "eBPF" --force-backend cpu:ebpf_sched || rc=1
fi
if [ "$rc" -ne 0 ]; then
    echo "FAIL: the sample after a stop is not the mean over the time it covers"
    exit 1
fi
echo "OK: the sample after a stop is the mean over the time it covers"
