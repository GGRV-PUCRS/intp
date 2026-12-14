# SYNC.md — relationship to the research repository

`intp` is the production line. [**across-intp**](https://github.com/GGRV-PUCRS/across-intp)
(formerly intp-comparison) is the public research repository where the
measured variants, the benchmark campaigns and the papers live: its
`v0.1.0` release is the SBAC-PAD 2026 artifact, and the JSA article cites
its `v0.2.2` release for the code and the `v0.2.1` record for the data. Decision codes in comments here refer to across-intp's
logs unless another log is named: `D` entries to `DECISIONS.md`, `C`
entries to `docs/DECISIONS-container.md`, `S` entries to
`bench/iada/DECISIONS-sim-experiments.md`.

## The contract: pinned re-sync

- **Current pin:** across-intp **`a1aad1a7277e`**, tag `v0.2.2`
  (2026-11-24), recorded in
  [ADR-0014](docs/design/0014-resync-v0.2.2-cpu-norm.md). The audit read
  `release/v0.2.2` at `5d90acc`, whose tree the tag's merge commit carries
  unchanged.
  Earlier pins: `a214643cb1be` (tag `v0.2.1`,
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
- **Between syncs** the two repositories evolve independently. Fixes
  belong in `intp`; experiments belong in across-intp.
- **A re-sync** names one across-intp commit reachable from its `main`
  (preferably a tag), diffs every origin below between the previous pin
  and the new one, classifies each hunk (already present, port,
  intentional divergence, research-only), and lands as a new ADR here
  plus a decision entry there. Not a cherry-pick.

## Intentional divergences at the current pin

Recorded in ADR-0012: intp resolves cgroup targets over the whole
subtree (v2.1 reads the top cgroup only), marks the guest
architectural-cache `llcmr` fallback as degraded, and reports where the
`mbw` ceiling came from.

Recorded in ADR-0013: intp runs both lineages in one binary
(`--engine auto|stable|ebpf`); under `auto` the eBPF `cpu`, `llcmr` and
`netp` backends step aside for per-PID targets, and the eBPF `cpu`
backend inside a KVM guest. `--engine=stable` and `--engine=ebpf`
reproduce v2.1 and v3.3 without those rules, except for per-cgroup
`blk` on the eBPF engine (ADR-0015, below).

Recorded in ADR-0014: the `--cpu-norm` basis is reported by
`--print-schema` instead of a `# cpu normalization:` line in the TSV,
which keeps its legacy header.

Recorded in [ADR-0015](docs/design/0015-ebpf-blk-request-owner.md):
per-cgroup `blk` on the eBPF engine charges a request to its owner
cgroup (`bio->bi_blkg`, read at `block_rq_issue`) when the target has
its own io controller, and otherwise to its submitter (stamped at
`block_rq_insert`). v3.3 gates on the task current at
`block_rq_complete`, which runs in interrupt context, and tops up
writeback bytes at `block_bio_complete`. `intp_agg.bpf.{c,h}` diverge
from the origin in the blk programs, the `rq_start` map and
`intp_config.target_has_io`; the system-wide `blk` path and the C7
model are unchanged. A re-sync keeps this divergence.

Recorded in [ADR-0016](docs/design/0016-imc-cas-encoding-from-sysfs.md):
`perfev.c` encodes the Intel IMC CAS_COUNT events from the kernel's
`cas_count_read`/`cas_count_write` sysfs aliases (or the
`cas_count_{read,write}_sch{0,1}` aliases on Granite Rapids and Sierra
Forest) and their scale, and uses the fixed Skylake-SP encoding (event
0x04, umask 0x03/0x0c) of v0.2/v1.1/v2/v2.1 only when the PMU has no
`cas_count` alias. That encoding equals the kernel's only on SNB-EP
through Skylake-SP: on Ice Lake-SP it counts no writes, on Sapphire
Rapids one DDR5 sub-channel (half the traffic), and on Granite Rapids
it is not CAS_COUNT. across-intp keeps the hardcoded encoding; the fix
lives here and is only recorded upstream.

## Provenance map

Origins are paths in across-intp. Each was first ported at
`2e87b30fc762`, audited at `24f26e5a5df1` (ADR-0012), at `a214643cb1be`
(ADR-0013), where the v0.2.1 changes were ported, and at v0.2.2
(ADR-0014), where the cgroup cpu normalization was ported.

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
| `src/backends/ebpf/intp_agg.bpf.{c,h}` (frozen except the per-cgroup blk divergence, ADR-0015) | `variants/v3.3-ebpf-core-cgroup/src/intp_agg.bpf.{c,h}` |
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
The release-blocking run happens on the RDT testbed via
`tests/regression/run-remote-gate.sh` (step 5).
