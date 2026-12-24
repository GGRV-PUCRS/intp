#!/bin/bash
# SPDX-License-Identifier: MIT
#
# test-two-intps.sh -- mbw and llcocc of a target while something else wants
# its threads in another resctrl group: a second intp for the same target, or
# for a part of it, or whoever limits the memory bandwidth of the process.
#
# A thread is in one monitoring group at a time. Through 0.11.0 the second
# intp took the threads of the first one, and nobody looked after those of a
# process target, so that mbw read about 0 from then on. Those of a cgroup went
# to and fro, and each of the two read a part.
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
cg=/sys/fs/cgroup/intp-two-$$
mounted="" data="" first="" second="" said="" load=""

cleanup() {
    [ -z "$load" ] || kill "$load" 2>/dev/null || true
    wait 2>/dev/null || true
    [ ! -d "$ctrl" ] || rmdir "$ctrl"
    # The last dd of the loop ends by itself, and the cgroup is busy until
    # then.
    for _ in $(seq 100); do
        if [ ! -d "$cg" ] || rmdir "$cg/in" "$cg" 2>/dev/null; then
            break
        fi
        sleep 0.05
    done
    [ -z "$mounted" ] || umount "$fs"
    rm -f "$data" "$first" "$second" "$said"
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
if ! mkdir -p "$cg/in" 2>/dev/null; then
    echo "SKIP: cannot create $cg"
    exit 77
fi

# A loop that reads a file of 256 MB over and over. Not with cat, which copies
# nothing where it uses splice().
data=$(mktemp -p /dev/shm)
first=$(mktemp)
second=$(mktemp)
said=$(mktemp)
head -c $((256 << 20)) /dev/zero > "$data"
(echo 0 > "$cg/in/cgroup.procs"
    while :; do dd if="$data" of=/dev/null bs=1M 2> /dev/null; done) &
load=$!
sleep 1

# A metric in each sample of a run, or a dash.
values() {
    sed -E 's/.*"system\.interference\.'"$1"'":([0-9.e+-]+).*/\1/; t; s/.*/-/' \
        "$2" | tr '\n' ' '
}

# It may be missing in a few samples, but is never much lower than in others.
steady() {
    values mbw "$1" | awk -v missing="$2" '{
            for (i = 2; i <= NF; i++)
                if ($i == "-") none++
                else if ($i > top) top = $i
            for (i = 2; i <= NF; i++)
                if ($i != "-" && $i < 0.4 * top) low = 1
            exit !(NF > 5 && top > 0 && !low && none <= missing) }'
}

# It is missing in the first five samples, and there in the last three.
later() {
    values "$1" "$second" | awk '{
            for (i = 1; i <= 5; i++) if ($i != "-") early = 1
            for (i = NF - 2; i <= NF; i++) if ($i == "-" || $i <= 0) none = 1
            exit !(NF > 9 && !early && !none) }'
}

rc=0
fail() {
    echo "FAIL: $*"
    rc=1
}

# The groups of the intps with these PIDs are gone.
ns=$(stat -L -c %i /proc/self/ns/pid)
gone() {
    local pid
    for pid; do
        if [ -d "$fs/mon_groups/intp_v2_rdt_${pid}_ns$ns" ] ||
            [ -d "$ctrl/mon_groups/intp_v2_rdt_${pid}_ns$ns" ]; then
            fail "a monitoring group stays"
        fi
    done
}

# The second one starts after 2 s, and goes on for 4 s after the first one. The
# last time the first one is killed, and its group stays.
two() {
    # shellcheck disable=SC2086 # an option and its value
    "$BIN" $1 -i 500ms -d "$3" > "$first" 2>/dev/null &
    local intp=$! other
    sleep 2
    # shellcheck disable=SC2086
    "$BIN" $2 -i 500ms -d 8s > "$second" 2> "$said" &
    other=$!
    if [ "$3" != 6s ]; then
        sleep 4
        kill -9 "$intp"
    fi
    wait "$intp" 2>/dev/null || true
    wait "$other" || fail "the second intp ends with an error"
    echo "${1%% *}, then ${2%% *}: mbw $(values mbw "$first")"
    echo "    the second one: mbw $(values mbw "$second")"
    echo "                    llcocc $(values llcocc "$second")"
    steady "$first" 0 ||
        fail "a second intp makes the first one lose the target"
    grep -q "another intp .*intp_v2_rdt_${intp}_ns$ns" "$said" ||
        fail "the second intp does not say why it has no mbw"
    if ! later mbw || ! later llcocc; then
        fail "the second intp has a value too early, or none in the end"
    fi
    gone "$intp" "$other"
}
two "-p $load" "-p $load" 6s
two "--cgroup $cg" "--cgroup $cg/in" 6s
two "--cgroup $cg/in" "--cgroup $cg" 60s

"$BIN" -p "$load" -i 500ms -d 5s > "$first" 2>/dev/null &
intp=$!
sleep 2.2
echo "$load" > "$ctrl/tasks"
wait "$intp"
echo "-p, moved to a control group: mbw $(values mbw "$first")"
steady "$first" 2 || fail "intp loses a process that is moved to a control group"
gone "$intp"
if [ "$rc" -ne 0 ]; then
    exit 1
fi
echo "OK"
