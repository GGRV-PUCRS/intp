#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# run-remote-gate.sh — the release-blocking RDT validation gate.
#
# Runs the gates that only an RDT-capable host can close, against the
# host given as the first argument. The gate host is a 2x Xeon Silver
# 4514Y host (Emerald Rapids, DDR5, kernel 7.3.8); any resctrl-capable
# target works.
#
#   DO NOT run this while the host is busy with a research campaign
#   or other validation runs. Coordinate with the operator first. Every step is
#   minutes, not hours; cleanup traps remove workloads, the scratch
#   tree, and any intp_v2_* resctrl mon_groups this run created.
#   Background load inflates the system-wide totals that step 6
#   compares against, so step 1 stops the gate on a busy host, and
#   steps 3-6 first wait for the load of the step before to settle.
#
# Usage:
#   tests/regression/run-remote-gate.sh user@host [step...]
#
#   steps (default: all release-blocking, i.e. 1-6):
#     1 preflight    capability matrix (expect resctrl/RDT, BTF, libbpf)
#                    + host-idle check: 2 s of busy cores, the three
#                    busiest processes and the utilization of the disk
#                    under INTP_REMOTE_SCRATCH; stops the gate past
#                    0.5 busy cores or 5 % disk. Steps 3-6 repeat the
#                    check and re-sample for up to INTP_GATE_IDLE_WAIT
#                    seconds before they stop the gate
#     2 build        meson setup + compile + unit/integration suites
#     3 live         root live suite (eBPF load-attach, threads of a
#                    process target, a shared PMU, a stopped intp, a target
#                    cgroup that is created again, a target in a resctrl
#                    control group, a long interface name, ctxsw
#                    amplification gate <= 1.10)
#     4 smoke        7/7-metric smoke + multi-domain resctrl sanity +
#                    RMID crash-reap check
#     5 parity       cross-variant parity vs the in-repo v2.1 / v3.3
#                    binaries (release-blocking; nets exempt
#                    per-cgroup; blk compared within model family)
#     6 attribution  per-cgroup attribution validation (heavy/idle
#                    ratio >= 8, idle <= 5%, conservation <= 25%)
#     7 ub22         OPTIONAL, human-coordinated: reboot to the
#                    kernel-5.15 leg and re-run 2-4
#     8 experimental OPTIONAL, non-blocking: portable-metrics + VM
#                    target first-pass validation (C26/C27)
#     9 guest        release-blocking from 0.10.0 when INTP_GUEST_SSH is
#                    set (then part of the default run): inside the KVM
#                    guest, mbw must read unavailable, llcocc must be the
#                    miss-ratio proxy or unavailable (never an RDT
#                    reading, never a bare 0), and llcmr must name its
#                    event family (ADR-0012); AUTO must not pick the
#                    eBPF llcmr, and the proxy must repeat llcmr in every
#                    sample (ADR-0019)
#
# Steps 1-6 (and 9 with a guest) green => the release may be tagged.
# Any red => fix in intp first (the fix is then ported to the affected
# across-intp variants, SYNC.md) and re-run the failed step; each step
# is independently re-runnable.
#
# Environment:
#   INTP_REMOTE_SCRATCH   remote scratch dir holding the intp checkout
#                         and its build (default /root/intp-gate). The
#                         gate creates it if missing and stops before
#                         step 1 when it cannot be created or written;
#                         point it at a writable local filesystem on
#                         the host. Step 1 samples the disk under it.
#   INTP_GATE_IDLE_MAX_CORES  the host-idle check stops past this many
#                         busy cores (default 0.5)
#   INTP_GATE_IDLE_MAX_DISK   ... past this utilization of the scratch
#                         disk, in percent (default 5)
#   INTP_GATE_IDLE_WAIT   seconds steps 3-6 wait for a busy host to
#                         settle before they stop (default 120; step 1
#                         does not wait)
#   INTP_GATE_IDLE_WARN_ONLY  1 = report a busy host and carry on
#   INTP_REMOTE_NO_PUSH   1 = do NOT rsync; validate an EXISTING checkout
#                         at ${SCRATCH}/intp that the operator keeps
#                         current by other means (e.g. git pull on the
#                         box). Saves the working-tree transfer when the
#                         remote already tracks the branch under test.
#                         Set SCRATCH=/root to point at /root/intp.
#   INTP_ACROSS_DIR       remote across-intp checkout for step 5
#                         (default /root/across-intp; read-only use)
#   INTP_SSH_OPTS         extra ssh options (e.g. -i ~/.ssh/id_ed25519)
#   INTP_GUEST_SSH        step 9: command run ON THE HOST to reach the
#                         guest, e.g. "ssh root@192.168.122.10". The guest
#                         keeps an intp checkout of the commit under test
#                         at INTP_GUEST_SCRATCH (default /root/intp) and
#                         builds it, unless INTP_GUEST_BIN is set.
#   INTP_GUEST_BIN        step 9: path ON THE HOST of an intp executable
#                         built from the commit under test for the guest's
#                         distribution (a guest image without a compiler).
#                         It is piped into the guest through
#                         INTP_GUEST_SSH (so no ssh -n there) and run; the
#                         guest needs its runtime libraries (PACKAGING.md).
#   INTP_GUEST_ENV        step 9: environment for the guest command, e.g.
#                         "LD_LIBRARY_PATH=/root/lib" (default empty).

set -euo pipefail

TARGET="${1:?usage: run-remote-gate.sh user@host [step...]}"
shift
STEPS=("${@:-1 2 3 4 5 6}")
[ $# -eq 0 ] && STEPS=(1 2 3 4 5 6)
[ $# -eq 0 ] && [ -n "${INTP_GUEST_SSH:-}" ] && STEPS+=(9)
GUEST_SCRATCH="${INTP_GUEST_SCRATCH:-/root/intp}"

SCRATCH="${INTP_REMOTE_SCRATCH:-/root/intp-gate}"
IDLE_MAX_CORES="${INTP_GATE_IDLE_MAX_CORES:-0.5}"
IDLE_MAX_DISK="${INTP_GATE_IDLE_MAX_DISK:-5}"
IDLE_WAIT="${INTP_GATE_IDLE_WAIT:-120}"
case "$IDLE_WAIT" in
'' | *[!0-9]*) echo "ERROR: INTP_GATE_IDLE_WAIT must be whole seconds" >&2; exit 2 ;;
esac
ACROSS="${INTP_ACROSS_DIR:-/root/across-intp}"
SSH="ssh ${INTP_SSH_OPTS:-} ${TARGET}"
REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"

log() { printf '\n=== [remote-gate] %s ===\n' "$*"; }

remote() { ${SSH} "set -euo pipefail; $*"; }

push_tree() {
	if [ "${INTP_REMOTE_NO_PUSH:-0}" = "1" ]; then
		log "no-push: validating existing ${TARGET}:${SCRATCH}/intp"
		remote "test -e ${SCRATCH}/intp/meson.build" || {
			echo "ERROR: ${SCRATCH}/intp is not an intp checkout" >&2
			exit 1
		}
		remote "cd ${SCRATCH}/intp && \
			echo 'checkout HEAD:' \$(git rev-parse --short HEAD 2>/dev/null || echo '?') \
			'clean='\$(test -z \"\$(git status --porcelain 2>/dev/null)\" && echo yes || echo no)"
		return 0
	fi
	log "rsync working tree -> ${TARGET}:${SCRATCH}/intp"
	rsync -a --delete --exclude=.git --exclude=build --exclude='build-*' \
		-e "ssh ${INTP_SSH_OPTS:-}" \
		"${REPO_ROOT}/" "${TARGET}:${SCRATCH}/intp/"
}

cleanup_remote() {
	# Preserve the exit code that triggered the trap: a passing run
	# must exit 0, not be clobbered by the cleanup ssh (which can
	# return 255 on a transient connection blip after a long run).
	local rc=$?
	log "cleanup: stray workloads + leaked mon_groups"
	# [s]: the remote bash -c carries this pattern in its own command
	# line, and a plain one made pkill kill the cleanup shell before
	# the mon_groups loop ran.
	remote "pkill -f '[s]tress-ng.*intp-gate' 2>/dev/null || true
		for g in /sys/fs/resctrl/mon_groups/intp_v2_*; do
			[ -d \"\$g\" ] && rmdir \"\$g\" 2>/dev/null || true
		done" >/dev/null 2>&1 || true
	exit "$rc"
}
trap cleanup_remote EXIT

# The scratch directory has to exist before step 1 samples its disk and
# before step 2 pushes into it: rsync creates only the last level of the
# destination, so a missing scratch directory failed step 2 with rc 11.
ensure_scratch() {
	local rc=0
	remote "mkdir -p ${SCRATCH} && test -w ${SCRATCH}" || rc=$?
	[ "$rc" -eq 0 ] && return 0
	if [ "$rc" -eq 255 ]; then
		echo "ERROR: ssh to ${TARGET} failed" >&2
	else
		echo "ERROR: cannot create or write the remote scratch directory ${TARGET}:${SCRATCH};" >&2
		echo "       set INTP_REMOTE_SCRATCH to a writable directory on the host" >&2
	fi
	exit 1
}

# Host-idle check. Background load lands in the system-wide totals that
# step 6 compares the per-cgroup sums against: with stress-ng --cpu 3
# --hdd 1 running outside the gate's cgroups, cpu conservation read 0.311
# against the 0.25 limit, so a busy host fails the gate falsely. Busy
# cores come from /proc/stat, the busiest processes from
# /proc/<pid>/stat, and the disk is the whole device under the scratch
# directory in /proc/diskstats (io_ticks), so load on another partition
# of the same device counts too.
# idle_sample: one 2 s sample, printed; rc 0 idle, 3 busy, else failure.
idle_sample() {
	remote "python3 - ${SCRATCH} ${IDLE_MAX_CORES} ${IDLE_MAX_DISK}" <<'PY'
import os, re, sys, time

WINDOW = 2.0
scratch = sys.argv[1]
try:
    max_cores, max_disk = float(sys.argv[2]), float(sys.argv[3])
except ValueError:
    sys.exit('host idle: bad threshold %r / %r' % (sys.argv[2], sys.argv[3]))
hz = os.sysconf('SC_CLK_TCK')


def cpu():
    # user..steal; guest time is already inside user
    v = [int(x) for x in open('/proc/stat').readline().split()[1:9]]
    return sum(v), v[3] + v[4]


def procs():
    out = {}
    for p in os.listdir('/proc'):
        if not p.isdigit():
            continue
        try:
            s = open('/proc/%s/stat' % p).read()
        except OSError:
            continue
        r = s.rindex(')')
        f = s[r + 2:].split()
        out[p] = (s[s.index('(') + 1:r], int(f[11]) + int(f[12]))
    return out


def unescape(m):
    return re.sub(r'\\([0-7]{3})', lambda g: chr(int(g.group(1), 8)), m)


def block_dev(path):
    """maj:min of the block device under path, or None."""
    st = os.stat(path)
    mm = '%d:%d' % (os.major(st.st_dev), os.minor(st.st_dev))
    if os.path.exists('/sys/dev/block/' + mm):
        return mm
    # btrfs and other anonymous-device filesystems: the mount's source
    real, best, src = os.path.realpath(path), -1, None
    for line in open('/proc/self/mountinfo'):
        pre, post = line.split(' - ', 1)
        mnt = unescape(pre.split()[4])
        if real == mnt or real.startswith(mnt.rstrip('/') + '/'):
            if len(mnt) >= best:
                best, src = len(mnt), unescape(post.split()[1])
    if src and src.startswith('/dev/'):
        try:
            rd = os.stat(src).st_rdev
            return '%d:%d' % (os.major(rd), os.minor(rd))
        except OSError:
            pass
    return None


def disk_of(path):
    """(partition, whole disk) names in /proc/diskstats, or (None, None)."""
    mm = block_dev(path)
    if mm is None:
        return None, None
    node = os.path.realpath('/sys/dev/block/' + mm)
    part = os.path.basename(node)
    if os.path.exists(os.path.join(node, 'partition')):
        node = os.path.dirname(node)
    return part, os.path.basename(node)


def io_ticks(name):
    for line in open('/proc/diskstats'):
        f = line.split()
        if f[2] == name:
            return int(f[12])
    return None


part, disk = disk_of(scratch)
t0, i0 = cpu()
p0 = procs()
d0 = io_ticks(disk) if disk else None
w0 = time.monotonic()
time.sleep(WINDOW)
t1, i1 = cpu()
p1 = procs()
d1 = io_ticks(disk) if disk else None
dt = time.monotonic() - w0

busy = ((t1 - i1) - (t0 - i0)) / hz / dt
top = sorted(((p1[p][1] - p0[p][1], p1[p][0], p) for p in p1 if p in p0),
             reverse=True)[:3]
util = None
if d0 is not None and d1 is not None:
    util = (d1 - d0) / (dt * 1000.0) * 100.0
load = ' '.join(open('/proc/loadavg').read().split()[:3])

print('host idle: %.2f busy cores of %d over %.1f s (loadavg %s)'
      % (busy, os.cpu_count(), dt, load))
print('host idle: busiest %s' % ', '.join(
    '%s[%s] %.2f' % (n, p, t / hz / dt) for t, n, p in top))
if util is None:
    print('host idle: no block device under %s; disk not checked' % scratch)
else:
    print('host idle: %s is on %s; disk %s %.1f %% busy'
          % (scratch, part, disk, util))
over = busy > max_cores or (util is not None and util > max_disk)
print('host idle: %s (limits %g busy cores, %g %% disk)'
      % ('BUSY' if over else 'IDLE', max_cores, max_disk))
sys.exit(3 if over else 0)
PY
}

# require_idle WAIT: stop the gate (or warn) when the host is busy. With
# WAIT > 0, re-sample every 10 s for up to WAIT seconds first, so a step
# starts once leftover load, from the step before or from outside the
# gate, has settled.
require_idle() {
	local wait="$1" start="$SECONDS" rc
	while :; do
		rc=0
		idle_sample || rc=$?
		[ "$rc" -eq 0 ] && return 0
		if [ "$rc" -ne 3 ]; then
			echo "ERROR: host-idle sampler failed (rc=$rc)" >&2
			exit 1
		fi
		[ $((SECONDS - start)) -lt "$wait" ] || break
		echo "host idle: waiting for the load to settle ($((wait - SECONDS + start)) s left)"
		sleep 10
	done
	if [ "${INTP_GATE_IDLE_WARN_ONLY:-0}" = "1" ]; then
		echo "WARNING: host is not idle; INTP_GATE_IDLE_WARN_ONLY=1, carrying on" >&2
		return 0
	fi
	echo "ERROR: host is not idle; stop the load above, or raise" >&2
	echo "       INTP_GATE_IDLE_MAX_CORES / INTP_GATE_IDLE_MAX_DISK /" >&2
	echo "       INTP_GATE_IDLE_WAIT, or set INTP_GATE_IDLE_WARN_ONLY=1" >&2
	echo "       to run anyway" >&2
	exit 1
}

step1_preflight() {
	log "step 1: preflight"
	remote "uname -r
		test -f /sys/kernel/btf/vmlinux && echo 'BTF: ok'
		mount | grep -q resctrl || mount -t resctrl resctrl /sys/fs/resctrl
		grep -q . /sys/fs/resctrl/info/L3_MON/mon_features
		echo 'resctrl mon_features:' \
			\$(cat /sys/fs/resctrl/info/L3_MON/mon_features | tr '\n' ' ')
		echo 'num_rmids:' \$(cat /sys/fs/resctrl/info/L3_MON/num_rmids)
		pkg-config --modversion libbpf
		command -v clang bpftool meson ninja stress-ng >/dev/null &&
			echo 'toolchain: ok'
		# leftover state check before measuring anything
		ls /sys/fs/resctrl/mon_groups/ | grep -v '^\$' || echo 'mon_groups: clean'"
	require_idle 0
}

step2_build() {
	log "step 2: build + default test suites"
	push_tree
	remote "cd ${SCRATCH}/intp
		rm -rf build
		meson setup build
		meson compile -C build
		meson test -C build --print-errorlogs"
}

step3_live() {
	log "step 3: live suite (eBPF load-attach, threads, amplification gate)"
	require_idle "$IDLE_WAIT"
	remote "cd ${SCRATCH}/intp
		meson test -C build --suite live --print-errorlogs"
}

step4_smoke() {
	log "step 4: 7/7 smoke + resctrl sanity + RMID crash-reap"
	require_idle "$IDLE_WAIT"
	remote "cd ${SCRATCH}/intp
		BIN=./build/src/cli/intp
		\$BIN --print-schema
		OUT=\$(\$BIN -d 10 -i 1 -f jsonl)
		for m in netp nets blk mbw llcmr llcocc cpu; do
			echo \"\$OUT\" | grep -q \"system.interference.\$m\" ||
				{ echo \"MISSING \$m\"; exit 1; }
		done
		echo '7/7 metrics present'
		echo \"domains: \$(ls /sys/fs/resctrl/mon_data | grep -c mon_L3)\"
		# RMID crash-reap: kill a -p run mid-flight, confirm the next
		# run reaps the leaked group
		stress-ng --cpu 1 --timeout 30 &
		SPID=\$!
		\$BIN -p \$SPID -i 1 -d 30 -f jsonl >/dev/null &
		IPID=\$!
		sleep 3 && kill -9 \$IPID
		sleep 1
		LEAKED=\$(ls /sys/fs/resctrl/mon_groups/ | grep -c intp_v2_ || true)
		echo \"leaked groups after SIGKILL: \$LEAKED (expect >= 1)\"
		\$BIN -p \$SPID -i 1 -d 3 -f jsonl >/dev/null
		AFTER=\$(ls /sys/fs/resctrl/mon_groups/ | grep -c intp_v2_ || true)
		kill \$SPID 2>/dev/null || true
		echo \"groups after reaping run: \$AFTER (expect 0)\"
		[ \"\$AFTER\" -eq 0 ]"
}

step5_parity() {
	log "step 5: cross-variant parity vs v2.1 / v3.3 (release-blocking, cgroup mode)"
	require_idle "$IDLE_WAIT"
	# v3.3 (ebpf-core-cgroup) only counts under a cgroup target -- it
	# silent-zeros system-wide -- and per-cgroup resctrl monitoring
	# cannot run concurrently across arms (RMID contention), so xval runs
	# the arms sequentially against ONE workload cgroup. Set it up here.
	remote "cd ${SCRATCH}/intp
		test -d ${ACROSS} || { echo 'across-intp checkout missing'; exit 1; }
		CG=/sys/fs/cgroup/intp-xval-gate
		mkdir -p \$CG
		echo '+cpu +memory +io' > /sys/fs/cgroup/cgroup.subtree_control 2>/dev/null || true
		trap 'rmdir \$CG 2>/dev/null || true' EXIT
		INTP_XVAL_ACROSS_DIR=${ACROSS} INTP_XVAL_CGROUP=\$CG \
			tests/regression/xval.sh --cross ./build/src/cli/intp"
}

step6_attribution() {
	log "step 6: per-cgroup attribution validation"
	require_idle "$IDLE_WAIT"
	remote "cd ${SCRATCH}/intp
		tests/regression/validate-attribution.sh ./build/src/cli/intp"
}

step7_ub22() {
	log "step 7: ub22 5.15 leg — HUMAN-COORDINATED REBOOT REQUIRED"
	echo "Reboot the box to the Ubuntu 22.04 / kernel 5.15 entry, then"
	echo "re-run: $0 ${TARGET} 2 3 4"
}

step8_experimental() {
	log "step 8: experimental (non-blocking): portable metrics + VM target"
	remote "cd ${SCRATCH}/intp
		BIN=./build/src/cli/intp
		\$BIN --experimental --portable-metrics -d 10 -i 1 -f jsonl |
			tail -3
		echo 'portable smoke done (adjudication: bench/analyze-portable.py in across-intp)'"
}

step9_guest() {
	log "step 9: in-guest semantics (release-blocking with INTP_GUEST_SSH)"
	[ -n "${INTP_GUEST_SSH:-}" ] || {
		echo "ERROR: step 9 needs INTP_GUEST_SSH (host-side command to reach the guest)" >&2
		exit 1
	}
	# Build in the guest, or pipe in a binary built for it
	# (INTP_GUEST_BIN), then assert on the host side: the schema and
	# one short JSONL run come back over the nested ssh.
	local gbin="${GUEST_SCRATCH}/build/src/cli/intp"
	local prep="cd ${GUEST_SCRATCH} &&
			echo guest HEAD: \$(git rev-parse --short HEAD 2>/dev/null || echo ?) &&
			rm -rf build && meson setup build >/dev/null &&
			meson compile -C build >/dev/null"
	if [ -n "${INTP_GUEST_BIN:-}" ]; then
		gbin=/tmp/intp-gate-guest-bin
		prep="cat > ${gbin} && chmod +x ${gbin}"
		remote "test -x '${INTP_GUEST_BIN}' && ${INTP_GUEST_SSH} '${prep}' < '${INTP_GUEST_BIN}'"
	else
		remote "${INTP_GUEST_SSH} '${prep}'"
	fi
	local run="env ${INTP_GUEST_ENV:-} ${gbin}"
	remote "${INTP_GUEST_SSH} 'systemd-detect-virt && ${run} --version' &&
		${INTP_GUEST_SSH} '${run} --print-schema' \
			>/tmp/intp-guest-schema.json &&
		${INTP_GUEST_SSH} '${run} -d 3 -i 1 -f jsonl' \
			>/tmp/intp-guest-samples.jsonl &&
		python3 - /tmp/intp-guest-schema.json /tmp/intp-guest-samples.jsonl <<'PY'
import json, sys
schema = json.load(open(sys.argv[1]))['metrics']
rows = [json.loads(l) for l in open(sys.argv[2]) if l.strip()]
m = lambda k: schema['system.interference.' + k]
bad = []
if m('mbw').get('available'):
    bad.append('mbw available in a guest (backend %s)' % m('mbw').get('backend'))
occ = m('llcocc')
if occ.get('available') and occ.get('backend') != 'proxy_from_miss_ratio':
    bad.append('llcocc backend %s in a guest (expect proxy or unavailable)' % occ.get('backend'))
mr = m('llcmr')
if mr.get('available') and mr.get('event_family') not in ('arch_cache_refs', 'll_read', 'vendor_raw'):
    bad.append('llcmr without event_family')
if mr.get('backend') == 'ebpf_perf':
    bad.append('AUTO picked the eBPF llcmr in a guest (ADR-0019 defers it)')
for r in rows:
    vals = r.get('metrics', {})
    if 'system.interference.mbw' in vals:
        bad.append('mbw emitted in a guest sample: %r' % vals['system.interference.mbw'])
        break
# The proxy repeats llcmr of the same sample, clamped at 0.99 (ADR-0019).
if occ.get('backend') == 'proxy_from_miss_ratio':
    for r in rows:
        vals = r.get('metrics', {})
        a = vals.get('system.interference.llcmr')
        b = vals.get('system.interference.llcocc')
        if a is not None and b is not None and abs(min(a, 0.99) - b) > 1e-6:
            bad.append('llcocc proxy %r differs from llcmr %r' % (b, a))
            break
print('guest llcmr family:', mr.get('event_family'), '| llcocc:', occ.get('backend'),
      '| mbw available:', m('mbw').get('available'), '| samples:', len(rows))
if not rows:
    bad.append('no JSONL samples from the guest')
for b in bad:
    print('FAIL:', b)
sys.exit(1 if bad else 0)
PY"
}

# Every step but 7 (a reboot note) and 9 (the guest) works in SCRATCH.
for s in "${STEPS[@]}"; do
	case "$s" in
	7 | 9) ;;
	*) ensure_scratch; break ;;
	esac
done

for s in "${STEPS[@]}"; do
	case "$s" in
	1) step1_preflight ;;
	2) step2_build ;;
	3) step3_live ;;
	4) step4_smoke ;;
	5) step5_parity ;;
	6) step6_attribution ;;
	7) step7_ub22 ;;
	8) step8_experimental ;;
	9) step9_guest ;;
	*) echo "unknown step: $s" >&2; exit 2 ;;
	esac
done

log "requested steps complete"
