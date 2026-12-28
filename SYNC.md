# SYNC.md — relationship to the research repository

`intp` is the production line. [**across-intp**](https://github.com/GGRV-PUCRS/across-intp)
(formerly intp-comparison) is the public research repository where the
measured variants, the benchmark campaigns and the papers live: its
`v0.1.0` release is the SBAC-PAD 2026 artifact, and the JSA article cites
its `v0.3.1` release for the code (across-intp D54) and the `v0.2.1`
record for the data.
Decision codes in comments here refer to across-intp's
logs unless another log is named: `D` entries to `DECISIONS.md`, `C`
entries to `docs/DECISIONS-container.md`, `S` entries to
`bench/iada/DECISIONS-sim-experiments.md`.

## The contract: pinned re-sync

- **Current pin:** across-intp **`af5e3546d434`**, signed tag `v0.3.1`
  (2026-12-27), recorded in
  [ADR-0022](docs/design/0022-resync-across-intp-v0.3.1.md). At this pin
  the code that measures is the same in both repositories.
- **History:** the first port was a one-way freeze at **`2e87b30fc762`**
  (branch `feat/container-based-interference`, 2026-06-10, across-intp
  D10). Every ported file carries a provenance header naming its origin
  path at that commit. The port was verified file by file against the
  originals (formulas, constants, vendor event codes, branch order,
  status assignments); the only intended additions are documented in the
  file headers and commit messages (RMID hygiene; ADR-0001
  registration). D11 and D12 were back-ported before 0.9.0. The pins since
  then, each with its audit:

  | Tag | Commit | Recorded in |
  | --- | --- | --- |
  | `v0.3.1` | `af5e3546d434` | [ADR-0022](docs/design/0022-resync-across-intp-v0.3.1.md) |
  | `v0.2.6` | `e4b0e4cce1b2` | [ADR-0019](docs/design/0019-guest-llc-readings.md) |
  | `v0.2.4` | `a45ebefa291a` | [ADR-0018](docs/design/0018-resync-across-intp-v0.2.4.md) |
  | `v0.2.3` | `e0cb443acfa6` | [ADR-0017](docs/design/0017-resync-across-intp-v0.2.3.md) |
  | `v0.2.2` | `a1aad1a7277e` | [ADR-0014](docs/design/0014-resync-v0.2.2-cpu-norm.md) |
  | `v0.2.1` | `a214643cb1be` | [ADR-0013](docs/design/0013-engines-and-resync-v0.2.1.md) |
  | `v0.2.0` | `24f26e5a5df1` | [ADR-0012](docs/design/0012-resync-across-intp.md) |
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

One correction is newer than the pin and has to be ported to v2.1 and v3.3:

- `membw_est` of a cgroup goes by a clock on each CPU (0.13.0). The variants
  go by the time of the counters, with which the kernel can go on after the
  cgroup has left the CPU, and can read too high. `membw_est` of the whole host
  and of processes, and `llcmr`, are not affected.

These differences are kept:

- **Engines** (ADR-0013, ADR-0017). intp runs both lineages in one binary
  (`--engine auto|stable|ebpf`). Under `auto` the eBPF `netp` backend steps
  aside for per-PID targets, and the eBPF `cpu` backend always: intp reads
  `cpu.stat` or `/proc/stat`. `--engine=stable` and `--engine=ebpf` reproduce
  v2.1 and v3.3 without those rules.
- **Upper limits** (ADR-0018, ADR-0022). `llcmr` and `llcocc` stop at 99, as in
  v2.1, and at 100 in v3.3. `mbw` stops at 99 too, and in v3.3 only with
  `--clip-mbw`.
- **Reports** (ADR-0012, ADR-0014). `--print-schema` says where the ceiling of
  `mbw` comes from and what the basis of `--cpu-norm` is. The variants say so
  in a line of the header or on stderr.
- **`llcmr` of v3.1** is still a sample of one event in 10000, since bpftrace
  cannot read a counter
  ([ADR-0021](docs/design/0021-count-llc-events.md)).

## What went from intp to across-intp

Most corrections since the first port were found in intp. v0 to v1.1 do not
share this code, and v3.1 has them as far as bpftrace allows.

| intp | across-intp | What |
| --- | --- | --- |
| 0.10.0 | `v0.2.3` (D25, D26, C41) | `blk` of a cgroup by the owner of the request ([ADR-0015](docs/design/0015-ebpf-blk-request-owner.md)); the encoding of the events of the Intel memory controllers ([ADR-0016](docs/design/0016-imc-cas-encoding-from-sysfs.md)), all sockets, and the ceiling of `mbw` |
| 0.10.0 | `v0.2.4` (D27) | cache events of the whole host on every CPU, the interface of `netp`, the threads that enter a cgroup |
| 0.10.1 | `v0.2.5` (D29) | the `llcocc` proxy repeats `llcmr` (ADR-0019) |
| 0.10.1 | `v0.2.6` (D30) | the test for added context switches ([ADR-0020](docs/design/0020-ctxsw-amplification-test-statistic.md)) |
| 0.11.0, 0.12.0 | `v0.2.8` (D34, D35) | sockets and L3 caches, counters per thread, hosts with many disks or interfaces, targets that go away |
| 0.12.0 | `v0.3.0` (D39, D42, D45) | the wrong readings that across-intp D38 lists, and those on AMD and ARM; cache events are counted (ADR-0021) |
| 0.13.0 | `v0.3.1` (D48, D49) | the counters of the whole host next to a program that counts a cgroup; a target that has ended |
| 0.13.0 | not yet | `membw_est` of a cgroup (see above) |

In the other direction, intp took the changes of `v0.2.1` (ADR-0013),
`--cpu-norm` (ADR-0014) and the eBPF `cpu` from `sched_stat_runtime`
(ADR-0018).

## Provenance map

Origins are paths in across-intp at the first port, `2e87b30fc762`, and each
was audited again at every pin. Since `v0.3.0` v3.3 has the modules that it
shares with v2.1 in `common/`, and `src/intp_agg.c` is split: the loader of the
BPF programs is in `src/programs.c`, and what makes the values in
`src/sample.c`.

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
| `src/backends/ebpf/intp_agg.bpf.{c,h}` (frozen; identical to the origin at `v0.3.1` but for comments, ADR-0022) | `variants/v3.3-ebpf-core-cgroup/src/intp_agg.bpf.{c,h}` |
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
