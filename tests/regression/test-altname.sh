#!/bin/bash
# SPDX-License-Identifier: MIT
#
# test-altname.sh -- --iface and --target-vm take the alternative names of an
# interface, which can have more than 15 characters.
#
# Through 0.11.0 a longer one was "no such network interface". Where the name
# is cut, another interface can have what is left of it, and so it is here.
#
# Requires root, and an ip and a kernel that have alternative names (77 =
# skipped without them): wired as the opt-in 'live' meson suite. The binary
# comes from $1 or INTP_BIN. The interfaces are in a network namespace of the
# test.

set -eu

BIN=${1:-${INTP_BIN:-./build/src/cli/intp}}

if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'meson compile' first"
    exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (makes a network namespace)"
    exit 1
fi
if [ -z "${INTP_TEST_NETNS:-}" ]; then
    INTP_TEST_NETNS=1 exec unshare --net --mount bash "$0" "$BIN"
fi

mount -t sysfs sysfs /sys
alt=intp-altname-$(printf '%0114d' 0)
if ! ip link add intp0 type dummy 2>/dev/null ||
    ! ip link property add dev intp0 altname "$alt" 2>/dev/null; then
    echo "SKIP: no dummy interface or no alternative names"
    exit 77
fi
ip link add "${alt:0:15}" type dummy
ip address add 192.0.2.1/24 dev intp0
ip link set intp0 up

while :; do echo intp > /dev/udp/192.0.2.2/9; sleep 0.01; done &
trap 'kill $!; wait 2>/dev/null || true' EXIT

netp() {
    "$BIN" --engine=stable --nic-speed-bps 1000000 -f jsonl -i 300ms \
        -d 300ms "$@" 2>&1 |
        sed -n 's/.*"system\.interference\.netp":\([^,}]*\).*/\1/p; /^intp: no/p'
}

rc=0
for how in --iface "--experimental --target-vm"; do
    # shellcheck disable=SC2086
    long=$(netp $how "$alt") short=$(netp $how "${alt:0:15}")
    echo "$how: ${long:-unavailable}, and ${short:-unavailable} for the other"
    awk -v l="$long" -v s="$short" \
        'BEGIN { exit !(l + 0 > 0 && s == "0.0") }' || rc=1
done
if [ $rc -ne 0 ]; then
    echo "FAIL: not the traffic of the interface with that alternative name"
    exit 1
fi
echo "OK"
