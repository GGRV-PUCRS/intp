#!/bin/bash
# SPDX-License-Identifier: MIT
#
# test-loop.sh -- blk of the eBPF backend counts the I/O on a loop device once.
#
# The disk that holds the file of a loop device shows requests for the same
# I/O, and through 0.11.0 blk added up both. Here the file is in memory: the
# whole host has no I/O on a disk, and a cgroup that reads the device has some.
#
# Requires root, BTF and loop devices (77 = skipped without them): wired as the
# opt-in 'live' meson suite. The binary comes from $1 or INTP_BIN.

set -eu

BIN=${1:-${INTP_BIN:-./build/src/cli/intp}}

if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'meson compile' first"
    exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (BPF load needs CAP_BPF/CAP_PERFMON)"
    exit 1
fi
if [ ! -e /sys/kernel/btf/vmlinux ]; then
    echo "SKIP: kernel has no BTF"
    exit 77
fi

cg=/sys/fs/cgroup/intp-loop-$$
loop="" load=""
file=$(mktemp -p /dev/shm)

cleanup() {
    [ -z "$load" ] || kill "$load" 2>/dev/null || true
    wait 2>/dev/null || true
    # The last dd ends by itself, and the cgroup is busy until then.
    for _ in $(seq 100); do
        if [ ! -d "$cg" ] || rmdir "$cg" 2>/dev/null; then
            break
        fi
        sleep 0.05
    done
    [ -z "$loop" ] || losetup --detach "$loop"
    rm -f "$file"
}
trap cleanup EXIT

truncate -s 64M "$file"
if ! loop=$(losetup --find --show "$file" 2>/dev/null); then
    echo "SKIP: no loop device"
    exit 77
fi
if ! mkdir "$cg" 2>/dev/null; then
    echo "SKIP: cannot create $cg"
    exit 77
fi
# Not every dd can read with iflag=direct: empty the cache instead.
(echo 0 > "$cg/cgroup.procs"
    while :; do
        blockdev --flushbufs "$loop"
        dd if="$loop" of=/dev/null bs=64k 2> /dev/null
    done) &
load=$!

# The mean of blk over the samples of a run, 1 for 100 %, or nothing.
blk() {
    "$BIN" --engine=ebpf "$@" -i 1s -d 3s 2>/dev/null |
        grep -oE '"system\.interference\.blk":[0-9.e+-]+' | cut -d: -f2 |
        awk '{ s += $1 } END { if (NR) print s / NR }'
}

# The time of all requests of the disks so far, in ms: other programs may use
# them meanwhile.
disks() {
    awk 'FILENAME !~ /\/(loop|dm-)/ { s += $11 } END { printf "%.0f", s }' \
        /sys/block/*/stat
}

before=$(disks)
host=$(blk)
others=$(($(disks) - before))
group=$(blk --cgroup "$cg")
echo "blk: ${host:-unavailable} for the whole host, where the disks had" \
    "requests for $others ms in 3 s, ${group:-unavailable} for the cgroup"
if ! awk -v h="${host:-1}" -v o="$others" -v g="${group:-0}" \
    'BEGIN { exit !(g > 0.05 && h - o / 3000 < g / 3) }'; then
    echo "FAIL: the loop device counts for the whole host, or not for the cgroup"
    exit 1
fi
echo "OK"
