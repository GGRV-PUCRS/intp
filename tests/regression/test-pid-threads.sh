#!/bin/bash
# SPDX-License-Identifier: MIT
#
# test-pid-threads.sh -- a process target counts every thread of the
# process, also the ones that were running before intp started.
#
# stress-ng --memthrash runs one process whose threads do the work while
# the main thread waits for them. A perf event on the PID alone counts the
# main thread, so through 0.10.2 llcmr and membw_est read 0 here.
#
# Requires root, stress-ng and a PMU (77 = skipped without one): wired as
# the opt-in 'live' meson suite. The binary comes from $1 or INTP_BIN.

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
if ! command -v stress-ng > /dev/null; then
    echo "SKIP: stress-ng not installed"
    exit 77
fi
if ! "$BIN" --engine=stable -f jsonl -i 200ms -d 200ms 2>/dev/null |
    grep -q 'system\.interference\.llcmr'; then
    echo "SKIP: no cache counters on this host (no PMU?)"
    exit 77
fi

out=$(mktemp)
stress-ng --memthrash 1 --memthrash-method random --timeout 30 > /dev/null 2>&1 &
load=$!
trap 'kill "$load" 2>/dev/null || true; rm -f "$out"' EXIT
sleep 3

# The worker is the stress-ng process with the most threads.
pid=0 threads=0
for p in "$load" $(pgrep -P "$load") $(pgrep -P "$(pgrep -P "$load" | head -1)" || true); do
    n=$(find "/proc/$p/task" -mindepth 1 -maxdepth 1 2>/dev/null | wc -l)
    if [ "$n" -gt "$threads" ]; then
        pid=$p threads=$n
    fi
done
if [ "$threads" -lt 2 ]; then
    echo "ERROR: stress-ng --memthrash started no threads"
    exit 1
fi

"$BIN" -p "$pid" --experimental --portable-metrics -i 1s -d 3s > "$out" 2>/dev/null
last=$(tail -n 1 "$out")

value() {
    printf '%s\n' "$last" | grep -oE "\"$1\":[0-9.e+-]+" | cut -d: -f2 || true
}
llcmr=$(value system.interference.llcmr)
membw=$(value system.portable.membw_est)
if [ -z "$llcmr" ] || [ -z "$membw" ]; then
    echo "FAIL: llcmr or membw_est unavailable for a process with $threads threads"
    exit 1
fi
if ! awk -v a="$llcmr" -v b="$membw" 'BEGIN { exit !(a > 0 && b > 0) }'; then
    echo "FAIL: llcmr=$llcmr membw_est=$membw for a busy process with $threads threads"
    exit 1
fi

echo "OK: llcmr=$llcmr membw_est=$membw bytes/s over $threads threads of PID $pid"
