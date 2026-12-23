# ADR-0017 — Re-sync with across-intp v0.2.3: the 0.10.0 gate fixes in both repositories

- **Status:** Accepted
- **Date:** 2026-12-12
- **Deciders:** Lead maintainer
- **As built:** the last section says where 0.11.0 differs
- **Supersedes:** [ADR-0014](0014-resync-v0.2.2-cpu-norm.md) as the current pin (its audit stays the baseline for the v0.2.2 sync), and the rule of [ADR-0012](0012-resync-across-intp.md) §6 that fixes found in intp stay in intp
- **Amends:** [ADR-0015](0015-ebpf-blk-request-owner.md) and [ADR-0016](0016-imc-cas-encoding-from-sysfs.md): across-intp now carries both rules, so neither is a divergence at this pin
- **Amended by:** [ADR-0018](0018-resync-across-intp-v0.2.4.md) (across-intp v0.2.4 ported the §4 changes opened by intp 0.10.0 and corrected the v3.3 `llcocc` denominator; they are no longer divergences)
- **Related:** [SYNC.md](../../SYNC.md), across-intp `DECISIONS.md` D25 and D26, `docs/DECISIONS-container.md` C41

## Context

Gating intp 0.10.0 on a new RDT host, a 2x Xeon Silver 4514Y host
(Emerald Rapids, DDR5, kernel 7.3.8; 4 of 16 memory channels
populated), found four defects
that intp had inherited from across-intp v2.1 and v3.3. intp fixed them
first:

1. the Intel IMC CAS_COUNT encoding, right only up to Skylake-SP
   (ADR-0016, `648d523`);
2. uncore IMC events opened on CPU 0 only, so a multi-socket host read
   its first socket (`de3a531`);
3. per-cgroup eBPF `blk` gated on the task current at
   `block_rq_complete`, which runs in interrupt context (ADR-0015,
   `2e4317a`);
4. an `mbw` ceiling that counted every `uncore_imc_*` sysfs entry as a
   memory channel: unpopulated channels, and the four
   `uncore_imc_free_running_*` PMUs of Sapphire Rapids and Emerald
   Rapids (same uncore driver) (`d303651`).

across-intp ported all four into its variants and released them as
`v0.2.3` on 2026-12-12. Its D25 also replaced the SYNC.md rule that a
fix lives in intp and is only recorded upstream: the two repositories
are now kept in mutual sync.

## Decision

**1. Pin.** intp is synced with across-intp **`e0cb443acfa6`**, the
commit of the signed tag `v0.2.3` (the merge of across-intp PR #16 into
`main`). PR #17 (`DECISIONS.md` and README wording, merged after the
tag) is not part of the pin.

**2. Audit** (`git log`/`git diff a1aad1a7277e e0cb443acfa6`, PRs #7 to
#16; #14 was closed unmerged in favour of #15). "Has it" means intp
already carries the change or the change was ported from intp; nothing
upstream is still needed here.

| Upstream change | Origin | intp |
| --- | --- | --- |
| #7: v0.2.2 Zenodo DOI (D24) | `CITATION.cff`, README, `DECISIONS.md` | Does not apply (docs) |
| #8: v1.1 IMC PMU range 73..80 and host calibration from `intp-detect.sh`; v1 CQM breakage dated to kernel 4.14 | v1.1 helper, v1 docs | Does not apply (v1.x is not an intp origin) |
| #9: SBAC-PAD 2026 DOI and BibTeX in the README | README | Does not apply (docs); intp made its own citation fix in 0.10.0 |
| #10: `fig-arch` vocabulary, stale notes closed | `bench/plot/`, docs | Does not apply (research-only) |
| #11: harness ceiling from populated channels (C41) | `shared/intp-detect.sh` | Does not apply (harness); intp's own rule is `d303651` |
| #12: IMC CAS_COUNT from the sysfs aliases (D25 item 1) | v2.1 `perfev.{c,h}`, `mbw.c` (`188f2c2`); also v0.2, v1.1, v2 | Has it (ADR-0016, ported from intp) |
| #12: uncore IMC opened on every CPU of the PMU cpumask, free-running PMUs skipped (D25 item 2, C41) | v2.1 `perfev.c` (`dd01463`); also v0.2, v1.1, v2 | Has it (`de3a531`, ported from intp) |
| #12: per-cgroup `blk` by request owner, else submitter (D25 item 3) | v3.3 `intp_agg.bpf.{c,h}`, `intp_agg.c` (`c56cbf3`) | Has it (ADR-0015, ported from intp) |
| #12: per-PID `blk` by submitter (D25 item 4) | v3, v3.2 | Does not apply (no intp origin; intp has no per-PID `blk`) |
| #13: CI builds and tests every variant; guards for the frozen `v0-stap-2022`, private host names and the harness ceiling | `.github/`, `ci/` | Does not apply (CI) |
| #15: the harness passes its `mbw` ceiling to v2 and v3.1 | `bench/run-intp-bench.sh` | Does not apply (harness); intp takes `--mem-bw-max-bps` or its own detection |
| #16: v2/v2.1 ceiling from populated channels on every socket (D26 item 1) | v2.1 `detect.{c,h}`, `tests/test-detect.c` (`b71d032`) | Has it (`d303651`, ported from intp) |
| #16: seven built ELF files untracked, CI rejects tracked binaries (D26 item 2) | variant trees | Does not apply; intp tracks no binaries |
| D26 and C41 corrections: the JSA campaign's v2.1 cells used a self-detected 422.4 GB/s ceiling, so banked v2.1 `mbw` needs a 1.5 factor | `DECISIONS.md`, `docs/DECISIONS-container.md` | Does not apply (research data); intp's CHANGELOG records the same 422.4 GB/s for its own earlier releases |

**3. Engine parity, checked on the sources.** Both sides were
normalized with intp's `.clang-format` and diffed at `e0cb443`.

- v2.1 `src/detect.c` against `src/core/detect.c`: the ceiling uses the
  same channel sources in the same order (EDAC pairs, dmidecode DIMMs
  capped at boxes x sockets, boxes x sockets, 2) and the same parsers.
  intp also flags a fallback channel count or speed
  (`ceiling_fallback`, ADR-0012) and says why dmidecode gave no speed.
- v2.1 `src/perfev.c` against `src/backends/common/perfev.c`: alias
  resolution, the IMC event sets, the fixed Skylake-SP fallback, the
  per-cpumask open and the free-running skip are the same code. intp's
  additions are `PERFEV_LLC_ARCH` (ADR-0012), a larger path buffer in
  `pmu_type()`, a shared fd-append helper, and from 0.10.0 the
  system-wide LL-cache events on every online CPU (§4).
- v2.1 `src/mbw.c` against `src/backends/mbw/mbw_stable.c`: the IMC
  init, its stderr lines and the `imc_fixed_encoding` note match. intp
  adds `event_encoding` to `--print-schema` and lets the
  `ceiling_fallback` note take precedence.
- The `uncore_imc` sysfs fixtures of the v2.1 tests and intp's
  `tests/fixtures/sysfs/uncore_imc/` are identical apart from the paths
  in their READMEs.
- v3.3 `src/intp_agg.bpf.{c,h}` against `src/backends/ebpf/`: identical
  except the provenance header and comments that cite ADR-0015 where
  upstream cites D25, once the D14 figure below is ported. Upstream's
  `cgroup_has_controller(args.cgroup, "io")` sets `target_has_io` as
  `ebpf_loader.c` does through `procutil_cgroup_has_controller()`, and
  `blk_ebpf.c` computes `blk` as v3.3's `compute_sample` does.
- Missed by ADR-0012: across-intp D14 (in `v0.2.0`) replaced the stale
  "188-390x" context-switch amplification of V3 with the camera-ready
  "194-416x" and the draft "section V-D" with "§V-B". intp still
  carried the old figure in the `intp_agg.bpf.c` file comment,
  `tests/regression/test-no-ctxsw-amplification.sh` (header and
  messages; the 1.10 threshold is unchanged) and
  `bench/gates/capture-groundtruth.sh`. Ported here.

**4. Divergences at this pin.**

- *Closed.* Per-cgroup eBPF `blk` (ADR-0015) and the IMC encoding
  (ADR-0016) are upstream rules now. `--engine=ebpf` reproduces the
  per-cgroup `blk` of v3.3 at `v0.2.3`, and `--engine=stable` the v2.1
  `mbw` of `v0.2.3` on Ice Lake-SP and later and on multi-socket hosts.
  Neither reproduces v3.3 or v2.1 of `v0.2.2` and earlier for those
  metrics.
- *Kept.* The divergences recorded in ADR-0012, ADR-0013 and ADR-0014
  (subtree target resolution, degraded guest `llcmr`, the reported
  ceiling source, the `auto` defer rules, the `--cpu-norm` basis in
  `--print-schema`).
- *Opened by intp 0.10.0, to be ported.* System-wide `llcmr`, the
  `llcocc` proxy and `membw_est` now open one LL-cache event pair per
  online CPU; v2.1 still opens CPU 0 only. Until v2.1 has the fix,
  system-wide `--engine=stable` `llcmr` and `membw_est` differ from v2.1
  on any host with more than one CPU.
- *Opened by intp 0.10.0, to be ported.* The `netp` denominator
  interface is the default-route interface, then the first physical
  interface that is up by name; v2.1 and v3.3 still take the first
  interface that is up in readdir order. Runs that pass `--iface` or
  `--nic-speed-bps` agree.
- *Widened, then fixed in both.* The `auto` defer rule for the eBPF
  `cpu` backend now applies outside KVM guests too, so under
  `--engine=auto` intp reads `cpu.stat` or `/proc/stat`. v3.3 credited
  on-CPU time at `sched_switch` and under-counted rarely preempted
  tasks; across-intp #19 (D27 item 5) makes v3, v3.1, v3.2 and v3.3 sum
  `sched_stat_runtime` instead, and intp's BPF program takes the same
  change, so `--engine=ebpf` still reproduces v3.3, now without the
  defect.
- *Opened by intp 0.10.0, to be ported.* The resctrl rescan of a cgroup
  target runs every sample and writes only the TIDs the group lacks;
  v2.1 and v3.3 re-assign the whole member set on the first five
  samples and then every fifth, so a task that enters the cgroup from
  outside later is counted in `mbw` and `llcocc` up to five samples
  late. Long-lived workloads that fork inside the cgroup read the same.
- *Known, not changed.* intp has no eBPF-specific `llcocc` path: both
  engines read it through one resctrl backend, which divides the
  occupancy summed over every L3 domain by the L3 size of CPU 0 times
  the socket count and clamps at 99, as v2.1 does. v3.2 and v3.3
  (`resctrl_read_llcocc()`) divide the same sum by one socket's L3 and
  clamp at 100, so on a two-socket host v3.3 reads twice
  `--engine=ebpf` until it saturates; single-socket hosts agree. `--llc-size-bytes` is taken as the whole denominator on
  every side, so runs that pass it, as `xval.sh` does, agree too. The
  L3-size x sockets rule itself understates the total on parts with
  several L3 instances per socket (AMD Zen CCDs), which resctrl also
  sums; this is not validated on such hardware and is left as it is.
- *Known, not changed.* Per-cgroup `nets` on the eBPF engine is v3.3's
  byte-share proxy (across-intp C2), with the same BPF programs: the
  target's socket bytes over the device bytes of every non-loopback
  interface, veth and bridge devices included, so traffic that crosses
  a veth pair or a bridge counts more than once in the denominator.
  On the gate host a single traffic source behind a veth pair read
  0.51 of its share, and one behind the docker bridge 0.33. The stable
  `nets` backends are system-wide only.

**5. Mutual sync.** A fix found in either repository is ported to every
affected part of the other: intp's backends, or every affected
across-intp variant except `v0-stap-2022`, which stays frozen as the
snapshot equivalent to the original IntP. Published results keep their
releases and DOIs; the port is recorded in across-intp's decision logs
and, at the next re-sync, in an ADR here. Intentional divergences
remain possible and are recorded in SYNC.md.

## Consequences

- With an across-intp checkout at `v0.2.3`, `xval.sh --cross` should
  find per-cgroup `blk` agreeing between `--engine=ebpf` and v3.3, and
  `mbw` agreeing between `--engine=stable` and v2.1 on Sapphire Rapids,
  Emerald Rapids and two-socket hosts. Against `v0.2.2` the ADR-0015 and ADR-0016
  differences remain.
- v2.1 at `v0.2.3` detects the same `mbw` ceiling as intp. `xval.sh`
  still pins `--mem-bw-max-bps` and `--llc-size-bytes` on every arm, so
  its comparisons do not depend on either side's detection.
- System-wide `llcmr`, `llcocc` (proxy) and `membw_est` keep a
  documented gap against v2.1 until the per-CPU fix is ported upstream.
- Validation at this ADR (kernel 7.0, eBPF build with
  `-Dwerror=true`): the unit and integration suites pass, including the
  new CPU-list cases. The release gate (`run-remote-gate.sh`) on the
  2x Xeon Silver 4514Y host has not been run for this commit yet.

## As built in 0.11.0

- `llcocc` divides by the sum of every last-level cache that `/sys` shows,
  so parts with several L3 instances per socket are no longer understated.
  This is tested on simulated `/sys` trees, not on such hardware.
- The sockets are counted from `/sys/devices/system/cpu`. across-intp still
  counts them from `/proc/cpuinfo` (SYNC.md).
