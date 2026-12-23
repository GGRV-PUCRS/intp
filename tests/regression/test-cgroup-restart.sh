#!/bin/bash
# SPDX-License-Identifier: MIT
#
# test-cgroup-restart.sh -- a cgroup target that is removed and created
# again, as when a service or a container restarts, goes on being measured.
#
# The perf events and the BPF programs that intp opened belong to the cgroup
# that is gone. Through 0.11.0 they counted nothing more, and their metrics
# read 0 until the end of the run.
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

cg=/sys/fs/cgroup/intp-restart-$$
if ! mkdir "$cg" 2>/dev/null; then
    echo "SKIP: cannot create $cg"
    exit 77
fi
out=$(mktemp)
buf=$(mktemp)
load="" intp=""

# A loop that reads a file of 64 MB over and over: some CPU time, and cache
# misses where there is a PMU. Not with cat, which copies nothing where it
# uses splice().
start_load() {
    (echo 0 > "$cg/cgroup.procs"
        while :; do dd if="$buf" of=/dev/null bs=1M 2> /dev/null; done) &
    load=$!
}

# The last dd of the loop ends by itself, and the cgroup is busy until then.
stop_load() {
    [ -z "$load" ] || kill "$load" 2>/dev/null || true
    wait "$load" 2>/dev/null || true
    load=""
    for _ in $(seq 100); do
        ! rmdir "$cg" 2>/dev/null || return 0
        sleep 0.05
    done
}

cleanup() {
    [ -z "$intp" ] || kill -KILL "$intp" 2>/dev/null || true
    stop_load
    rm -f "$out" "$buf"
}
trap cleanup EXIT

head -c 67108864 /dev/zero > "$buf"

# The mean of each metric in the first and in the last samples of a run in
# which the cgroup is created again.
restarted() {
    name=$1
    shift
    start_load
    "$BIN" "$@" --experimental --portable-metrics --cgroup "$cg" \
        -i 250ms -d 6s > "$out" 2>/dev/null &
    intp=$!
    sleep 2
    stop_load
    sleep 0.5
    mkdir "$cg"
    start_load
    wait "$intp" || true
    intp=""
    stop_load
    mkdir "$cg"

    awk -v name="$name" '
        {
            line[NR] = $0
        }
        function mean(metric, from, to,    i, n, sum) {
            for (i = from; i <= to; i++)
                if (match(line[i], "\"system[.][a-z]*[.]" metric "\":[0-9.e+-]+")) {
                    sum += substr(line[i], RSTART + index(substr(line[i], RSTART), ":"),
                                  RLENGTH - index(substr(line[i], RSTART), ":"))
                    n++
                }
            return n ? sum / n : -1
        }
        END {
            # The sample after the gap covers half an interval at least: over
            # next to no time it read 0 or every CPU busy.
            for (i = 7; i <= NR && !(gap && value >= 0); i++) {
                value = mean("cpu", i, i)
                if (value < 0) gap = 1
            }
            before = mean("cpu", 2, 6)
            printf "%s: cpu %.4g in the first sample after the gap\n", name, value
            if (!gap || value < 0.2 * before || value > 5 * before) bad = 1

            split("cpu llcmr membw_est", metric, " ")
            for (k = 1; k in metric; k++) {
                before = mean(metric[k], 2, 6)
                after = mean(metric[k], NR - 5, NR - 1)
                if (before <= 0) {
                    if (metric[k] == "cpu") bad = 1
                    continue
                }
                printf "%s: %s %.4g before, %.4g after\n", name, metric[k], before, after
                if (after < 0.2 * before) bad = 1
            }
            exit bad
        }' "$out"
}

rc=0
restarted "stable" --engine=stable || rc=1
if "$BIN" --probe > /dev/null 2>&1; then
    restarted "eBPF" --engine=ebpf || rc=1
fi
if [ "$rc" -ne 0 ]; then
    echo "FAIL: a metric is lost when the target cgroup is created again"
    exit 1
fi
echo "OK: the metrics go on when the target cgroup is created again"
