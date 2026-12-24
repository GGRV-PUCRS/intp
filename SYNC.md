# SYNC.md — relationship to the research repository

`intp` is the production line. [**across-intp**](https://github.com/GGRV-PUCRS/across-intp)
(formerly intp-comparison) is the public research repository where the
measured variants, the benchmark campaigns and the papers live: its
`v0.1.0` release is the SBAC-PAD 2026 artifact, and the JSA article cites
its `v0.2.8` release for the code (across-intp D37; it cited `v0.2.2` and
`v0.2.7` before) and the `v0.2.1` record for the data.
Decision codes in comments here refer to across-intp's
logs unless another log is named: `D` entries to `DECISIONS.md`, `C`
entries to `docs/DECISIONS-container.md`, `S` entries to
`bench/iada/DECISIONS-sim-experiments.md`.

## The contract: pinned re-sync

- **Current pin:** across-intp **`e4b0e4cce1b2`**, signed tag `v0.2.6`
  (2026-12-14), recorded in
  [ADR-0019](docs/design/0019-guest-llc-readings.md). The tag carries
  intp 0.10.1's fix of the `llcocc` proxy, ported to v2 and v2.1
  (across-intp D29, first tagged in `v0.2.5`), and ADR-0020's ctxsw
  amplification test, ported to v3.2 and v3.3 (D30). Apart from that
  test, v3.3 and the harness are unchanged since `v0.2.4`. `v0.2.7`
  (D31 to D33) changes across-intp's analysis and documentation, not
  the variants. `v0.2.8` (D34 to D36) changes the variants with fixes
  that intp has too (see below). So the pin stays at `v0.2.6`.
  Earlier pins: `a45ebefa291a` (tag `v0.2.4`,
  [ADR-0018](docs/design/0018-resync-across-intp-v0.2.4.md); the
  two-socket audit, across-intp D27: intp's 0.10.0 fixes for system-wide
  LL-cache events, the `netp` interface and the resctrl rescan, ported
  upstream, and the eBPF `cpu` fix, which intp took from it),
  `e0cb443acfa6` (tag `v0.2.3`,
  [ADR-0017](docs/design/0017-resync-across-intp-v0.2.3.md); the four
  defects the 0.10.0 gate found, fixed in intp first, across-intp D25,
  D26, C41), `a1aad1a7277e` (tag `v0.2.2`,
  [ADR-0014](docs/design/0014-resync-v0.2.2-cpu-norm.md); the audit
  read `release/v0.2.2` at `5d90acc`, whose tree the tag's merge commit
  carries unchanged), `a214643cb1be` (tag `v0.2.1`,
  [ADR-0013](docs/design/0013-engines-and-resync-v0.2.1.md)) and
  `24f26e5a5df1` (tag `v0.2.0`,
  [ADR-0012](docs/design/0012-resync-across-intp.md), across-intp D15).
- **History:** the first port was a one-way freeze at **`2e87b30fc762`**
  (branch `feat/container-based-interference`, 2026-06-10, across-intp
  D10). Every ported file carries a provenance header naming its origin
  path at that commit. The port was verified file by file against the
  originals (formulas, constants, vendor event codes, branch order,
  status assignments); the only intended additions are documented in the
  file headers and commit messages (RMID hygiene; ADR-0001
  registration). D11 and D12 were back-ported before 0.9.0.
- **Mutual sync** (since ADR-0017, across-intp D25). A defect found in
  either repository is fixed where it was found and then ported to
  every affected part of the other: intp's backends, or every affected
  across-intp variant except `v0-stap-2022`, which stays frozen as the
  snapshot equivalent to the original IntP. Experiments stay in
  across-intp; published results keep their releases and DOIs.
- **A re-sync** names one across-intp commit reachable from its `main`
  (preferably a tag), diffs every origin below between the previous pin
  and the new one, classifies each hunk (already present, port,
  intentional divergence, research-only), and lands as a new ADR here
  plus a decision entry there. Not a cherry-pick.

## Divergences at the current pin

Recorded in ADR-0012: intp resolves cgroup targets over the whole
subtree (v2.1 reads the top cgroup only), says when `llcmr` falls back to
the architectural cache events in a guest, and reports where the `mbw`
ceiling came from.

Recorded in ADR-0013: intp runs both lineages in one binary
(`--engine auto|stable|ebpf`); under `auto` the eBPF `cpu` and `netp`
backends step aside for per-PID targets, and the eBPF `cpu` backend
inside a KVM guest. `--engine=stable` and `--engine=ebpf`
reproduce v2.1 and v3.3 without those rules, except where noted below.

Recorded in ADR-0014: the `--cpu-norm` basis is reported by
`--print-schema` instead of a `# cpu normalization:` line in the TSV,
which has no header.

Recorded in ADR-0017: under `--engine=auto` the eBPF `cpu` backend
steps aside outside KVM guests too, so intp reads `cpu.stat` or
`/proc/stat`; `--engine=ebpf` reads `cpu` as v3.3 does.

Recorded in ADR-0020: `tests/regression/test-no-ctxsw-amplification.sh`
compares medians of 1 s samples against a baseline split around the
profiler's window, under a stress-ng switch pair paced at 500 Hz. It is
ported to across-intp v3.2 and v3.3 in
[v0.2.6](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.6)
([across-intp#23](https://github.com/GGRV-PUCRS/across-intp/pull/23), D30).

Recorded in ADR-0021: the eBPF engine reads `llcmr` and `membw_est` from
the perf backends that came from v2.1. v3, v3.2 and v3.3 sample these
events, one in 1000, and v3.1 one in 10000. The kernel limits the
interrupts of that, so under a heavy cache load they read `llcmr` near
100 % whatever it is.

Known and not changed (ADR-0018): `llcocc` is clamped at 99, as in
v2.1; v3.2 and v3.3 clamp at 100.

Fixed in intp 0.12.0 and not yet in across-intp. By reading, v2.1 has
these defects too, and v3.3 where the item says so:

- `llcmr` and `membw_est` of the eBPF engine count (ADR-0021, see above).
- `membw_est` and the memory controllers divide by the time between the two
  readings of each counter. v2 and v2.1 take one time for the metric.
- A cgroup that is created again goes on being measured. v3.3 looks up its
  ID once and reads 0 after that; the counters per cgroup of v2.1 do too.
- The counts of a shared PMU are scaled. v2.1 has `perfev_read_scaled()` and
  does not call it.
- `mbw` from the memory controllers is unavailable when one of them cannot be
  opened. v2.1 leaves that one out.
- `mbw` counts every memory channel on AMD, from Zen to Zen 3, and the
  requests to the memory on ARM. v2.1 counts one channel of eight on AMD, and
  its code for ARM is that of no event. Its raw codes of `llcmr` for AMD are
  those of another PMU, and those for ARM stay at 0 on a CPU without them.
- Without EDAC the ceiling of `mbw` on AMD has no more channels than the
  processor. v2.1 and v3.3 count two DIMMs in a channel as two.
- intp says when it starts which values go by a guess, are of the whole host
  although there is a target, or are not what the metric stands for. v2.1 has
  a status for some of these in its samples, but not in the TSV.
- The counters of a CPU that was offline, or of all after a suspend, are
  opened again. v2.1 and v3.3 leave that CPU out from then on.
- The counters need `CAP_PERFMON`. v2.1 asks for root.
- `cpu` of the whole host is the time that was not idle. This one, `cpu` of a
  process, `steal` and `nets` are divided by the time that has passed. v2 and
  v2.1 divide by the sum of all fields of `/proc/stat`, which is not that time,
  and which has that of KVM guests twice (`guest` is in `user` already).
- What the kernel adds to the CPU time at its clock tick, and does not fit into
  a short sample, counts in the next one. v2.1 and v3.3 cut it off.
- `cpu` of a process target has no value for a sample in which one ended.
  v2.1 leaves that process out, and measures another program that gets its ID
  later.
- `cpu` of a cgroup v1 directory is its CPU time. v2.1 reads the processes
  that were in it at the start.
- `--cpu-norm=cgroup` takes the CPUs of the nearest cgroup above that has
  them, and looks at the root of a cgroup namespace too. v2.1 and v3.3 look
  for the CPUs in the cgroup only, and not at the root.
- `cpu` and `schedlat` use the number of CPUs that are online at the sample.
  v2.1 and v3.3 take it at the start, and v2.1 for `nets` too.
- The BPF programs find the target from the cgroup of the task. v3.3 takes
  its depth from the path, which is wrong in a cgroup namespace and in the
  hybrid hierarchy of systemd: it reads 0 there. They look up to 64 levels
  above the task, v3.3 up to 16.
- `psi_mem`, `psi_io` and `schedthr` read the files of a cgroup with a long
  path. v2.1 cuts it at 299 characters, and takes the PSI of the host then.
- `netp` reads the interfaces of its own network namespace. v2.1 reads
  `/sys/class/net`, as v3.3 does for `--target-vm`: after `nsenter -n` it
  has those of the old one.
- `blk` has a baseline for each disk, and is unavailable when the kernel does
  not count one (`queue/iostats`). v2.1 has one baseline for all of them, and
  reads 0 when none is counted. The busy time of a disk is no longer than that
  of its requests where the kernel counts too much (Linux 5.0 to 5.17, and from
  6.10 on when none is left), and no shorter than that of each partition where
  it counts too little for the disk. v2.1 takes `io_ticks` of the disk as it is.
- `blk` of a cgroup counts once what it does on a volume (LVM, LUKS, md) or
  on a loop device with direct I/O. v2.1 adds up all the lines of `io.stat`.
- The BPF programs count apart the requests of loop devices and multipath
  ones, which the disks below show too
  ([ADR-0015](docs/design/0015-ebpf-blk-request-owner.md)). v3.3 counts both.
- intp says when `blk` from the BPF programs is without the pmem disks of the
  host, whose I/O does not come as requests. v3.3 reads 0 for them.
- The resctrl groups are in the control groups that the target is in, and the
  whole host is every control group. v2.1 and v3.3 use the default one only.
- A thread that another intp measures stays in its resctrl group. v2.1 takes
  the threads of another instance. All the instances of v3.3 use one group,
  `intp-v3.3`: one that starts or ends removes it, and each takes out the
  threads that are not in its cgroup.
- `mbw` and `llcocc` have no value for a sample in which a thread was out of
  the group, entered the cgroup or left it, and `mbw` has none for one in
  which an L3 cache got a count or lost it. v2.1 and v3.3 give what the group
  counted.
- `schedlat` and `psp` leave out what a thread did before it joined the
  target, and keep its baseline when it cannot be read. v2.1 adds all that it
  did since it started. For 16384 threads or more they have no value; v2.1
  adds up the first 16384. Nor have they one for a sample in which a thread
  ended, joined or left, which v2.1 leaves out.
- `netp` of a cgroup from BPF programs leaves `lo` out. v3.3 counts it.
- `nets` of a cgroup from BPF programs is its share of the bytes of all
  devices, and of all the time. v3.3 leaves `lo` out of those bytes, but not
  out of the bytes of the cgroup, and cuts the time at 100 % first.
- `nets` has no value for a sample in which a softirq counter started over, as
  each one does after 2^32. When it goes by packets, because `/proc/softirqs`
  cannot be read, it compares each interface. v2.1 subtracts the sums.

Fixed in intp 0.11.0 and ported to across-intp v2, v2.1, v3, v3.2 and v3.3
in [v0.2.8](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.8)
(D34, which says what each variant had): how sockets and L3 caches are
counted, the counters per thread of `llcmr` and `membw_est`, `netp` by
interface and by network namespace, `blk` and `nets` on hosts with many disks
or interfaces, `cpu` when a cgroup or a process goes away, the threads in the
resctrl group, the first interval, and the targets that are refused. v0 to
v1.1 and v3.1 do not share this code and were not audited.

Fixed in intp 0.12.0 and, in the same release, in v2 and v2.1 (D35):
each value is divided by the time that it covers, the `sysfs` backend of
`blk` reads the busy time, and `blk` is unavailable while the disk cannot be
read.

Fixed in intp 0.10.1 (ADR-0019) and ported to across-intp v2 and v2.1
in [v0.2.5](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.5)
(D29): the `llcocc` proxy repeats the `llcmr` value of the same sample
instead of reading the `llcmr` counters a second time.

Closed at v0.2.4 (ADR-0018): system-wide `llcmr`, the `llcocc` proxy
and portable `membw_est` open one LL-cache event pair per online CPU,
the `netp` interface is the default-route interface, and the resctrl
rescan of a cgroup target writes the TIDs the group lacks on every
sample. intp made these in 0.10.0 and across-intp v2.1 and v3.3 now
carry them. v3.3 also divided `llcocc` by the L3 size times the socket
count from then until `v0.2.8`, as v2.1 did, and intp before 0.11.0 (see
above). It sums eBPF `cpu` from `sched_stat_runtime`, as intp's BPF program
does.

Closed at v0.2.3 (ADR-0017): per-cgroup eBPF `blk` by request owner,
else submitter
([ADR-0015](docs/design/0015-ebpf-blk-request-owner.md)), and the
Intel IMC CAS_COUNT encoding from the kernel's sysfs aliases
([ADR-0016](docs/design/0016-imc-cas-encoding-from-sysfs.md)) were
intp-only through v0.2.2. across-intp v3.3 and v2.1 now carry them, as
well as the every-socket uncore reads and the populated-channel `mbw`
ceiling. Through 0.11.0 `intp_agg.bpf.{c,h}` differed from the origin only
in their header and comment wording.

## Provenance map

Origins are paths in across-intp. Each was first ported at
`2e87b30fc762`, audited at `24f26e5a5df1` (ADR-0012), at `a214643cb1be`
(ADR-0013), where the v0.2.1 changes were ported, at v0.2.2
(ADR-0014), where the cgroup cpu normalization was ported, and at
v0.2.3 (ADR-0017), which took intp's gate fixes upstream, and at
v0.2.4 (ADR-0018), which took intp's 0.10.0 fixes upstream and gave it
the eBPF `cpu` fix.

| intp | across-intp origin |
|---|---|
| `src/core/registry.c` (selection semantics) | `variants/v2.1-c-abi-cgroup/src/backend_registry.c` |
| `src/core/dispatcher.c` (cadence) | `variants/v2.1-c-abi-cgroup/intp-hybrid.c` (main loop) |
| `src/core/detect.{c,h}` | `variants/v2.1-c-abi-cgroup/{src/detect.c,include/detect.h}` |
| `src/backends/common/procutil.{c,h}` | `variants/v2.1-c-abi-cgroup/{src/procutil.c,include/procutil.h}` (+ `procutil_cgroup_has_controller`, ADR-0015) |
| `src/backends/common/resctrl.{c,h}` | `variants/v2.1-c-abi-cgroup/{src/resctrl.c,include/resctrl.h}` (+ hygiene additions: `reap`, `resctrl_rmid_budget_ok`, a lock on each group) |
| `src/backends/common/perfev.{c,h}` | `variants/v2.1-c-abi-cgroup/{src/perfev.c,include/perfev.h}` |
| `src/backends/netp/netp_stable.c` | `variants/v2.1-c-abi-cgroup/src/netp.c` |
| `src/backends/nets/nets_softirq.c` | `variants/v2.1-c-abi-cgroup/src/nets.c` |
| `src/backends/blk/blk_stable.c` | `variants/v2.1-c-abi-cgroup/src/blk.c` |
| `src/backends/mbw/mbw_stable.c` | `variants/v2.1-c-abi-cgroup/src/mbw.c` (+ hygiene in init) |
| `src/backends/llcmr/llcmr_perf.c` | `variants/v2.1-c-abi-cgroup/src/llcmr.c` |
| `src/backends/llcocc/llcocc_stable.c` | `variants/v2.1-c-abi-cgroup/src/llcocc.c` (+ hygiene in init) |
| `src/backends/cpu/cpu_procfs.c` | `variants/v2.1-c-abi-cgroup/src/cpu.c` |
| `src/backends/ebpf/cpu_ebpf.c` (cpu basis) | `variants/v3.3-ebpf-core-cgroup/src/{intp_agg.c,cgroup_cap.c}` (`compute_sample`, `--cpu-norm`) |
| `src/backends/ebpf/intp_agg.bpf.{c,h}` (frozen; equal to the origin at v0.2.6, unchanged since v0.2.4, ADR-0018, apart from comments, the two programs of `llcmr`, which are gone, ADR-0021, how far they look for the target above a task, the bytes of `lo` in `netp` and `nets`, and in `blk` the requests of loop and multipath devices and how a request finds its target, ADR-0015) | `variants/v3.3-ebpf-core-cgroup/src/intp_agg.bpf.{c,h}` |
| `src/backends/ebpf/ebpf_loader.c` + shims | `variants/v3.3-ebpf-core-cgroup/src/intp_agg.c` (split: skeleton lifecycle / map polling / compute_sample slices) |
| `src/output/tsv_legacy.c` (rendering) | `variants/v2.1-c-abi-cgroup/intp-hybrid.c` (`emit_tsv`/`format_value`) |
| `src/plugins/portable-metrics/` (stable-ABI backends) | `variants/v2.1-c-abi-cgroup/src/portable.c` |
| `src/plugins/portable-metrics/` (eBPF backends) | `variants/v3.3-ebpf-core-cgroup/src/intp_agg.c` (`--portable-metrics` block of the main loop) |
| `tests/unit/test_procutil.c`, `test_detect.c` | `variants/v2.1-c-abi-cgroup/tests/` |
| `tests/regression/xval.sh` | `shared/validate-cross-variant.sh` |
| `tests/regression/preflight.sh` | `shared/intp-preflight.sh` |
| `tests/regression/validate-attribution.sh` | `bench/validate-attribution.sh` |
| `bench/gates/` | `bench/plot/{analyze-faithfulness,cross-variant-correlation,extract-fragility}.py` |

Variants v0.x/v1.x (SystemTap) and v3/v3.1 (ring-buffer eBPF,
bpftrace) deliberately stay in across-intp as historical references
and structural evidence — see ARCHITECTURE.md "Heritage".

## Semantic ground truth

Metric formula questions are settled by across-intp's
`METRICS-ALIGNMENT.md` and `docs/METRICS-DEEP-DIVE.md` at the pin, surfaced here through ADR-0010 (semantic models). The
per-cgroup `nets` byte-share proxy divergence (upstream decision C2)
is encoded in the parity tooling, not just documented.

## Measurement guidance from across-intp

Some upstream decisions change no code intp shares, but change how its
readings should be taken. intp documents those for its users:

- **C43** (across-intp
  [v0.2.4](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.4)).
  The benchmark harness now gives every engine one ext4 work
  directory and the same swap limit, because the filesystem under a
  tenant's files and the tenant's swap limit changed `blk` and `mbw`
  more than the deployment did. The harness is research-only, so a
  re-sync ports nothing; the guidance is in
  [METRICS.md](docs/METRICS.md#comparing-tenants-filesystem-and-swap)
  and the man page's CAVEATS.
- **C44** (same release). The kubelet sets `memory.oom.group = 1` and, by
  default, no swap on a pod's container cgroup, so the first OOM kill
  ends the pod while the other engines lose one process. The harness
  writes `memory.oom.group = 0` and the other engines' swap limit into
  that cgroup after the pod starts. Research-only as well; the guidance
  is in the same METRICS.md section.
- **D28** (same release). MBM does not count memory traffic of the Data
  Streaming Accelerator: copies offloaded to it read `mbw` 0 for the
  tenant and show only in the system IMC. Recorded upstream without a
  code change; documented in the `mbw` entry of
  [METRICS.md](docs/METRICS.md#semantic-models-adr-0010).

## Re-running cross-repo parity

`tests/regression/xval.sh --cross` compares this repo's binary
against the v2.1/v3.3 binaries built from an across-intp checkout at the pin
(`INTP_XVAL_ACROSS_DIR`), with pinned normalizer overrides, the nets
exemption under cgroup scope, and blk compared within model families.
The release-blocking run happens on the RDT gate host via
`tests/regression/run-remote-gate.sh` (step 5), with
`INTP_ACROSS_DIR` checked out at the pin.
