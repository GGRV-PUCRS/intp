# SYNC.md — relationship to the research repository

`intp` is the production line. [**across-intp**](https://github.com/GGRV-PUCRS/across-intp)
(formerly intp-comparison) is the public research repository where the
measured variants, the benchmark campaigns and the papers live: its
`v0.1.0` release is the SBAC-PAD 2026 artifact, and the JSA article cites
its `v0.2.7` release for the code (across-intp D33; it cited `v0.2.2`
before) and the `v0.2.1` record for the data. Decision codes in comments here refer to across-intp's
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
  the variants, so the pin stays at `v0.2.6`.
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
subtree (v2.1 reads the top cgroup only), marks the guest
architectural-cache `llcmr` fallback as degraded, and reports where the
`mbw` ceiling came from.

Recorded in ADR-0013: intp runs both lineages in one binary
(`--engine auto|stable|ebpf`); under `auto` the eBPF `cpu`, `llcmr` and
`netp` backends step aside for per-PID targets, and the eBPF `cpu`
backend inside a KVM guest. `--engine=stable` and `--engine=ebpf`
reproduce v2.1 and v3.3 without those rules, except where noted below.

Recorded in ADR-0014: the `--cpu-norm` basis is reported by
`--print-schema` instead of a `# cpu normalization:` line in the TSV,
which has no header.

Recorded in ADR-0017: under `--engine=auto` the eBPF `cpu` backend
steps aside outside KVM guests too, so intp reads `cpu.stat` or
`/proc/stat`; `--engine=ebpf` reads `cpu` as v3.3 does.

Recorded in ADR-0019: under `--engine=auto` the eBPF `llcmr` steps
aside inside a VM, so a guest reads `llcmr` from a counting backend;
`--engine=ebpf` reads it as v3.3 does.

Recorded in ADR-0020: `tests/regression/test-no-ctxsw-amplification.sh`
compares medians of 1 s samples against a baseline split around the
profiler's window, under a stress-ng switch pair paced at 500 Hz. It is
ported to across-intp v3.2 and v3.3 in
[v0.2.6](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.6)
([across-intp#23](https://github.com/GGRV-PUCRS/across-intp/pull/23), D30).

Known and not changed (ADR-0018): `llcocc` is clamped at 99, as in
v2.1; v3.2 and v3.3 clamp at 100.

Fixed in intp 0.11.0 and not yet in across-intp. The code came from v2.1,
which has all of these defects. The other C and eBPF variants have some,
the count of sockets and L3 caches among them:

- For a process target, `llcmr` and `membw_est` open their counters on
  every thread of the process. v2 and v2.1 open them on each PID given,
  which counts the main thread and what it creates later, so a process
  whose worker threads were already running reads low, or 0. The same
  happens with a cgroup read without root, process by process.
- The sockets are counted from `/sys/devices/system/cpu`, not from the
  first 16 KiB of `/proc/cpuinfo`, and `llcocc` divides by the sum of the
  last-level caches, not by that of CPU 0 times the sockets. The value
  changes on hosts that number the CPUs of one socket first and on those
  with several L3 caches per socket.
- `netp` takes the difference per interface, and reads every network
  namespace that the target has at each sample, also one that has only `lo`
  or belongs to another user. It is unavailable while the counters cannot be
  read. With `--target-vm`, v2.1 and v3.3 read 0 then, and too high in the
  sample after; v2.1 reads the traffic of the host instead when the tap
  cannot be read at the start. `--iface` gives the link speed also for a
  target in network namespaces of its own and for a tap; v2.1 uses the
  interface of the default route.
- `cpu` survives a cgroup that is created again, and a process of a list
  that ends.
- The cache counters open on every online CPU or the backend is refused.
- The first interval starts when every counter is open.
- A target that does not exist, or that `/proc` hides from the user, is
  refused, and a process that a list names twice counts once.
- `--pids` and `--comm` take up to 4096 processes, and all of them join the
  resctrl group. v2.1 takes the first 256.
- The resctrl group of a cgroup target holds the threads of the cgroup and
  no others. v2.1 leaves out those after the first 8192, and adds what a
  member started and has moved to another cgroup. When the kernel refuses a
  thread, which is then in another control group, `mbw` and `llcocc` do not
  use resctrl. v2.1 reads 0. Newer kernels list a thread that has just ended
  as 0: intp reads the list again, and v2.1 adds itself to the group.
- `blk` and the `procfs` and `cgroup` backends of `netp`, as well as the
  fallback of `nets`, read every disk and interface. v2.1 stops after 64
  lines of `/proc/diskstats` and 32 interfaces.
- For a partition in `--disk`, `blk` of a cgroup takes the ceiling of its
  disk. v2.1 takes 500 MB/s for any SATA or SAS disk.

Fixed in intp 0.10.1 (ADR-0019) and ported to across-intp v2 and v2.1
in [v0.2.5](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.5)
(D29): the `llcocc` proxy repeats the `llcmr` value of the same sample
instead of reading the `llcmr` counters a second time.

Closed at v0.2.4 (ADR-0018): system-wide `llcmr`, the `llcocc` proxy
and portable `membw_est` open one LL-cache event pair per online CPU,
the `netp` interface is the default-route interface, and the resctrl
rescan of a cgroup target writes the TIDs the group lacks on every
sample. intp made these in 0.10.0 and across-intp v2.1 and v3.3 now
carry them. v3.3 also divides `llcocc` by the L3 size times the socket
count, as v2.1 does and intp did before 0.11.0 (see above), and sums eBPF
`cpu` from `sched_stat_runtime`, as intp's BPF program does.

Closed at v0.2.3 (ADR-0017): per-cgroup eBPF `blk` by request owner,
else submitter
([ADR-0015](docs/design/0015-ebpf-blk-request-owner.md)), and the
Intel IMC CAS_COUNT encoding from the kernel's sysfs aliases
([ADR-0016](docs/design/0016-imc-cas-encoding-from-sysfs.md)) were
intp-only through v0.2.2. across-intp v3.3 and v2.1 now carry them, as
well as the every-socket uncore reads and the populated-channel `mbw`
ceiling. `intp_agg.bpf.{c,h}` differ from the origin only in their
header and comment wording.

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
| `src/backends/common/resctrl.{c,h}` | `variants/v2.1-c-abi-cgroup/{src/resctrl.c,include/resctrl.h}` (+ hygiene additions: `resctrl_reap_stale`, `resctrl_rmid_budget_ok`) |
| `src/backends/common/perfev.{c,h}` | `variants/v2.1-c-abi-cgroup/{src/perfev.c,include/perfev.h}` |
| `src/backends/netp/netp_stable.c` | `variants/v2.1-c-abi-cgroup/src/netp.c` |
| `src/backends/nets/nets_softirq.c` | `variants/v2.1-c-abi-cgroup/src/nets.c` |
| `src/backends/blk/blk_stable.c` | `variants/v2.1-c-abi-cgroup/src/blk.c` |
| `src/backends/mbw/mbw_stable.c` | `variants/v2.1-c-abi-cgroup/src/mbw.c` (+ hygiene in init) |
| `src/backends/llcmr/llcmr_perf.c` | `variants/v2.1-c-abi-cgroup/src/llcmr.c` |
| `src/backends/llcocc/llcocc_stable.c` | `variants/v2.1-c-abi-cgroup/src/llcocc.c` (+ hygiene in init) |
| `src/backends/cpu/cpu_procfs.c` | `variants/v2.1-c-abi-cgroup/src/cpu.c` |
| `src/backends/ebpf/cpu_ebpf.c` (cpu basis) | `variants/v3.3-ebpf-core-cgroup/src/{intp_agg.c,cgroup_cap.c}` (`compute_sample`, `--cpu-norm`) |
| `src/backends/ebpf/intp_agg.bpf.{c,h}` (frozen; equal to the origin at v0.2.6 apart from comments, unchanged since v0.2.4, ADR-0018) | `variants/v3.3-ebpf-core-cgroup/src/intp_agg.bpf.{c,h}` |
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
