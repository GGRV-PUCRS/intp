# ADR-0018 — Re-sync with across-intp v0.2.4: the two-socket audit in both repositories

- **Status:** Accepted; pin superseded by [ADR-0019](0019-guest-llc-readings.md) (across-intp `v0.2.6`)
- **Date:** 2026-12-14
- **Deciders:** Lead maintainer
- **As built:** the last section says where 0.11.0 differs
- **Supersedes:** [ADR-0017](0017-resync-across-intp-v0.2.3.md) as the current pin (its audit stays the baseline for the v0.2.3 sync)
- **Amends:** ADR-0017 §4: the divergences intp 0.10.0 opened, to be ported, are closed at this pin, and so is the `llcocc` denominator
- **Related:** [SYNC.md](../../SYNC.md), across-intp `DECISIONS.md` D26, D27 and D28, `docs/DECISIONS-container.md` C42 to C45

## Context

ADR-0017 pinned across-intp `v0.2.3` and left three intp 0.10.0 fixes
to be ported upstream: system-wide LL-cache events on every online
CPU, the `netp` interface from the default route, and the resctrl
rescan of a cgroup target on every sample. It also recorded that v3.3
divided `llcocc` by one socket's L3, and that intp's BPF program had
taken the eBPF `cpu` fix (`sched_stat_runtime`) from across-intp PR #19
before that PR was tagged, so the provenance header of
`intp_agg.bpf.{c,h}` named a branch commit.

across-intp audited its variants and harness on the same 2x Xeon
Silver 4514Y host (Emerald Rapids, DDR5, kernel 7.3.8) as its D27,
ported the three fixes, corrected `llcocc` and `cpu`, and released the
result as `v0.2.4` on 2026-12-14.

## Decision

**1. Pin.** intp is synced with across-intp **`a45ebefa291a`**, the
commit of the signed tag `v0.2.4` (the merge of across-intp PR #19 into
`main`).

**2. Audit** (`git log`/`git diff e0cb443acfa6 a45ebefa291a`, PRs #17
to #19). "Has it" means intp already carries the change or the change
was ported from intp; nothing upstream is still needed here.

| Upstream change | Origin | intp |
| --- | --- | --- |
| #17: the SBAC-PAD v2 `mbw` needs both the encoding and the ceiling factor (D26) | README, `DECISIONS.md` | Does not apply (docs) |
| #18: the 4514Y host named Emerald Rapids | README, `DECISIONS.md`, fixture READMEs | Does not apply (docs); intp's docs already name it |
| #19: system-wide LL-cache events on every online CPU (D27 item 1) | v2.1 `perfev.{c,h}`, `llcmr.c`, `portable.c`; also v2 | Has it (ported from intp 0.10.0) |
| #19: `llcocc` divided by the L3 of CPU 0 times the socket count (D27 item 2) | v3.3 `resctrl/resctrl.{c,h}`, `detect/detect.{c,h}`; also v3, v3.2 | Has it: intp's resctrl backend has used that denominator since the first port, from v2.1 |
| #19: the `netp` interface from the default route, else the first physical interface that is up (D27 item 3) | v2.1 `detect.c`, v3.3 `detect/detect.c`, `shared/intp-detect.sh`; also v2, v3, v3.2 | Has it (ported from intp 0.10.0) |
| #19: the resctrl rescan writes the TIDs the group lacks on every sample (D27 item 4) | v2.1 `resctrl.c`, `procutil.{c,h}`; v3.3 `resctrl/resctrl.c`, `src/idset.{c,h}`, `src/intp_agg.c` | Has it (ported from intp 0.10.0) |
| #19: eBPF `cpu` from `sched_stat_runtime` (D27 item 5) | v3.3 `intp_agg.bpf.{c,h}`, `intp_agg.c`; also v3, v3.2 | Has it (taken from the PR before the tag; §3) |
| #19: v3 and v3.2 filter `cpu` on the TGID; v1 and v1.1 key on-CPU intervals by thread; v3.1 sums per CPU (D27 items 5 and 10) | v1, v1.1, v3, v3.1, v3.2 | Does not apply (no intp origin) |
| #19: harness fixes for containers, LXC, Kubernetes and VMs; one ext4 work directory and equal swap per engine; host load before a campaign (C43, C44, C45) | `bench/` | Does not apply (harness); the measurement guidance is in METRICS.md and SYNC.md |
| #19: the 15 Incus runs that profiled `init.scope` excluded by a checked table (C42) | `provenance/`, `bench/` | Does not apply (research data) |
| #19: MBM does not count Data Streaming Accelerator traffic (D28) | `DECISIONS.md` | Does not apply (no code change); the `mbw` entry of METRICS.md says so |

**3. Engine parity, checked on the sources.**

- v3.3 `src/intp_agg.bpf.{c,h}` against `src/backends/ebpf/`: normalized
  with intp's `.clang-format` and stripped of comments, they are
  identical at `a45ebefa291a`. The branch commit the header named
  (`7774863a9aab`) is in the tag's history and its BPF code is the
  tag's, so the port does not change; the header now names the tag.
- v3.3 `resctrl_read_llcocc()` now divides the summed occupancy by the
  L3 size times the socket count, and an `--llc-size-bytes` override
  is the whole denominator, as in intp's `llcocc_stable.c`.

**4. Divergences at this pin.**

- *Closed.* System-wide LL-cache events, the `netp` interface and the
  resctrl rescan (opened by intp 0.10.0 in ADR-0017), and the `llcocc`
  denominator. `--engine=stable` reproduces v2.1 of `v0.2.4` and
  `--engine=ebpf` reproduces v3.3 of `v0.2.4` for these, on multi-socket
  hosts too.
- *Kept.* The divergences recorded in ADR-0012, ADR-0013 and ADR-0014,
  and the `auto` defer rule for the eBPF `cpu` backend (ADR-0017):
  under `--engine=auto` intp reads `cpu.stat` or `/proc/stat`, which
  need no BPF program; `--engine=ebpf` reads `cpu` as v3.3 does.
- *Known, not changed.* `llcocc` is clamped at 99 in intp and v2.1 and
  at 100 in v3.2 and v3.3. The per-cgroup `nets` byte-share proxy of
  the eBPF engine (across-intp C2) counts a veth pair or a bridge more
  than once in the denominator, as ADR-0017 recorded.

**5. Measurement guidance.** C43, C44 and D28 change how intp's
readings of a tenant should be taken, not intp's code. They are
documented in METRICS.md, the man page's CAVEATS and SYNC.md.

## Consequences

- Against `v0.2.4`, `--engine=stable` and v2.1 open the same
  system-wide LL-cache events and take the same `netp` interface, and
  `--engine=ebpf` and v3.3 read the same `llcocc` on two-socket hosts
  without `--llc-size-bytes`, below the clamp. `xval.sh` pins
  `--llc-size-bytes` and `--mem-bw-max-bps` on every arm, so its
  comparisons agreed before and still do.
- ADR-0017's consequence that system-wide `llcmr`, `llcocc` (proxy)
  and `membw_est` keep a gap against v2.1 no longer holds at this pin.
- Validation: the release gate (`run-remote-gate.sh`) on the 2x Xeon
  Silver 4514Y host runs on the head of the 0.10.0 release branch that
  carries this ADR.

## As built in 0.11.0

- intp divides `llcocc` by the sum of every last-level cache, not by the L3
  of CPU 0 times the sockets, and counts the sockets from
  `/sys/devices/system/cpu`. v2.1 and v3.3 keep the rule above, which gives
  the same value on hosts with one L3 per socket whose sockets
  `/proc/cpuinfo` shows in its first 16 KiB (SYNC.md).
- The resctrl rescan of a cgroup target also gives back to the default group
  the threads that left the cgroup.
