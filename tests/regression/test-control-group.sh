#!/bin/bash
# SPDX-License-Identifier: MIT
#
# test-control-group.sh -- mbw of a target that has a process in a resctrl
# control group of its own, as when its cache or its memory bandwidth is
# limited.
#
# The kernel lets a thread into the monitoring groups of its own control group
# only. Through 0.11.0 intp had one group, in the default control group, and
# mbw was unavailable for such a target.
#
# Requires root, and a CPU with resctrl monitoring and allocation (77 =
# skipped without): wired as the opt-in 'live' meson suite. The binary comes
# from $1 or INTP_BIN.

set -eu

BIN=${1:-${INTP_BIN:-./build/src/cli/intp}}
fs=/sys/fs/resctrl

if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'meson compile' first"
    exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (resctrl and cgroups need privileges)"
    exit 1
fi

ctrl=$fs/intp-test-$$
cg=/sys/fs/cgroup/intp-control-$$
mounted="" data="" out="" loads=""

cleanup() {
    # shellcheck disable=SC2086
    [ -z "$loads" ] || kill $loads 2>/dev/null || true
    wait 2>/dev/null || true
    [ ! -d "$ctrl" ] || rmdir "$ctrl"
    # The last dd of each loop ends by itself, and the cgroup is busy until
    # then.
    for _ in $(seq 100); do
        if [ ! -d "$cg" ] || rmdir "$cg" 2>/dev/null; then
            break
        fi
        sleep 0.05
    done
    [ -z "$mounted" ] || umount "$fs"
    rm -f "$data" "$out"
}
trap cleanup EXIT

if [ ! -d "$fs/info" ]; then
    if ! mount -t resctrl resctrl "$fs" 2>/dev/null; then
        echo "SKIP: no resctrl on this host"
        exit 77
    fi
    mounted=yes
fi
if ! grep -qx mbm_total_bytes "$fs/info/L3_MON/mon_features" 2>/dev/null ||
    ! mkdir "$ctrl" 2>/dev/null; then
    echo "SKIP: resctrl has no MBM or no control groups here"
    exit 77
fi
if ! mkdir "$cg" 2>/dev/null; then
    echo "SKIP: cannot create $cg"
    exit 77
fi

# Two loops that read a file of 256 MB over and over, the second one in a
# control group of its own. Not with cat, which copies nothing where it uses
# splice().
data=$(mktemp -p /dev/shm)
out=$(mktemp)
head -c $((256 << 20)) /dev/zero > "$data"
for _ in 1 2; do
    (echo 0 > "$cg/cgroup.procs"
        while :; do dd if="$data" of=/dev/null bs=1M 2> /dev/null; done) &
    loads="$loads $!"
done
read -r a b <<< "$loads"
echo "$b" > "$ctrl/tasks"
sleep 1

# The mean of mbw over the samples of a run, or nothing.
mbw() {
    "$BIN" "$@" -i 1s -d 4s 2>/dev/null |
        grep -oE '"system\.interference\.mbw":[0-9.e+-]+' | cut -d: -f2 |
        awk '{ s += $1 } END { if (NR) print s / NR }'
}

both=$(mbw --cgroup "$cg")
one=$(mbw -p "$a")
other=$(mbw -p "$b")
echo "mbw: ${both:-unavailable} for the cgroup, ${one:-unavailable} and" \
    "${other:-unavailable} for the two processes"
if ! awk -v both="${both:-0}" -v a="${one:-0}" -v b="${other:-0}" 'BEGIN {
        exit !(a > 0 && b > 0 && both > 0.7 * (a + b) &&
               both < 1.4 * (a + b)) }'; then
    echo "FAIL: mbw does not count a process of another control group"
    exit 1
fi

# One that leaves the cgroup, and one that is there when intp ends, stay in
# their control group, and no group of intp stays.
"$BIN" --cgroup "$cg" -i 200ms -d 3s > "$out" 2>/dev/null &
intp=$!
group=mon_groups/intp_v2_rdt_${intp}_ns$(stat -L -c %i /proc/self/ns/pid)
sleep 1.5
if [ ! -d "$ctrl/$group" ]; then
    echo "FAIL: intp has no monitoring group in the control group"
    exit 1
fi
echo "$b" > /sys/fs/cgroup/cgroup.procs
sleep 0.5
if ! grep -qx "$b" "$ctrl/tasks" ||
    grep -qx "$b" "$ctrl/$group/tasks"; then
    echo "FAIL: a process that left the cgroup is not back in its control group"
    exit 1
fi
echo "$b" > "$cg/cgroup.procs"
wait "$intp"
if ! grep -qx "$b" "$ctrl/tasks"; then
    echo "FAIL: a process is not in its control group after intp ended"
    exit 1
fi
if [ -n "$(ls "$ctrl/mon_groups")" ] || [ -d "$fs/$group" ]; then
    echo "FAIL: intp left a monitoring group"
    exit 1
fi

# Processes that start and end all the time are in the group from their birth,
# and one that ends is not one that leaves the cgroup: no sample is lost.
if command -v stress-ng > /dev/null; then
    (echo 0 > "$cg/cgroup.procs"
        exec stress-ng --fork 4 --timeout 60s --quiet) &
    loads="$loads $!"
    sleep 0.5
    "$BIN" --cgroup "$cg" -i 100ms -d 4s > "$out" 2>/dev/null
    missing=$(grep -vc '"system\.interference\.mbw":' "$out" || true)
    echo "with processes that start and end: no mbw in $missing of" \
        "$(wc -l < "$out") samples"
    if [ "$missing" -gt 4 ]; then
        echo "FAIL: a process that ends passes for one that left the cgroup"
        exit 1
    fi
fi
echo "OK"
