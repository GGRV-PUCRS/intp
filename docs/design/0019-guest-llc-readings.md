# ADR-0019 — Guest LLC readings: a counting llcmr and a proxy that repeats it

- **Status:** Accepted; implemented for 0.10.1; pin superseded by [ADR-0022](0022-resync-across-intp-v0.3.1.md) (across-intp `v0.3.1`)
- **Date:** 2026-12-14
- **Deciders:** Lead maintainer
- **Amends:** [ADR-0012](0012-resync-across-intp.md) (the guest `llcmr` and `llcocc` rows)
- **Amended by:** [ADR-0021](0021-count-llc-events.md): `ebpf_perf` is gone, and `llcmr` counts under every engine
- **Supersedes:** [ADR-0018](0018-resync-across-intp-v0.2.4.md) as the current pin (across-intp `v0.2.6`)
- **Related:** [ADR-0010](0010-metric-semantic-models.md), [ADR-0017](0017-resync-across-intp-v0.2.3.md), [ADR-0018](0018-resync-across-intp-v0.2.4.md), across-intp `docs/DECISIONS-container.md` C26 and C36

## Context

Gate step 9 runs intp inside a KVM guest. It ran for the first time
after 0.10.0 was tagged, on an Ubuntu 24.04 guest with 8 vCPUs on a 2x
Xeon Silver 4514Y host (Emerald Rapids, DDR5, kernel 7.3.8). The step
passed with `-cpu host,pmu=off`. It failed with `pmu=on`, and the
follow-up found three problems.

1. **The `llcocc` proxy measured a window of microseconds.** The proxy
   is documented as repeating the `llcmr` value. It called a helper in
   the stable `llcmr` backend that read the counters again and consumed
   their deltas. Metrics are read in a fixed order with `llcmr` before
   `llcocc`, so the proxy saw only the time between the two reads, and
   its values were ratios of a handful of events. intp ported this code
   from across-intp v2.1, and across-intp v2 has it too. across-intp's
   own v2.1 log shows `llcmr` near 20 % while the proxy reads 0, 12.5,
   7.7, 6.7 and 6.25 %, which are 1/8, 1/13, 1/15 and 1/16. The defect
   stayed hidden on RDT hosts, where `llcocc` comes from resctrl.
2. **In a guest, AUTO chose the eBPF `llcmr`, and it read 0 at idle.**
   A vPMU refuses the LL read events, so the eBPF loader falls back to
   the architectural cache events, counted by overflow every 100 000
   events per CPU (across-intp v3.3, C25). The counters start at zero,
   so a CPU counts nothing until it has seen 100 000 misses. In an idle
   8-vCPU guest that took about 7 s per CPU. Every 1 s sample read 0,
   while `perf_hwcache` read 10–38 % and the raw counters 17–20 %.
   Under a streaming load the two backends agree (0.85).
3. **The eBPF `llcmr` published no event family.** The family came from
   the stable backend's state. With `ebpf_perf` active, `--print-schema`
   had no `event_family`, and the proxy, which checks for it, refused to
   initialise. `llcocc` then read unavailable instead of the proxy that
   ADR-0012 promises.

A fourth observation turned out to be an artifact of the test. Under
`stress-ng --cache` the guest's miss ratio fell (0.2 → 0.001) while the
host's rose. By default QEMU's `-cpu host` advertises a 16 MiB L3 to
the guest. stress-ng sizes its buffer from that (16 384 K), and the
buffer fits in one socket's 30 MiB physical L3. With `--cache-size 64M`
the guest reads 0.60, as the host does. Streaming and random-access
loads larger than the LLC read the same in the guest as on the host
(0.85 against 0.80, and 0.946 against 0.936). So the directional
reading of guest `llcmr` (C36) holds.

## Decision

1. **The proxy repeats the sample's `llcmr` value.** The core keeps the
   value each metric read in the current sample
   (`intp_core_last_value`). The proxy takes `llcmr`'s value from there
   and clamps it at 99, as before. It no longer reads counters, so it
   works with any `llcmr` backend and cannot disturb `llcmr`.
2. **Every `llcmr` backend publishes its event family.** The backend
   that initialises publishes it to the core
   (`intp_core_set_llcmr_family`):
   - the stable backends publish the family they already reported;
   - `ebpf_perf` publishes `arch_cache_refs` or `ll_read`, depending on
     whether the loader fell back.

   Under the fallback, `ebpf_perf` samples are `degraded` with the note
   `arch_cache_refs`, like the stable backends' samples.
3. **In AUTO, inside a VM, `ebpf_perf` defers to the counting
   backends,** as the eBPF `cpu` backend already defers (ADR-0017).
   `--engine=ebpf` or `--force-backend llcmr:ebpf_perf` still select it.
   With `ebpf_perf`, short samples at low rates read 0, and `llcocc` is
   unavailable under `--engine=ebpf`, as in across-intp v3.3, which has
   no proxy.
4. **Gate step 9 checks the new rules.** In AUTO, a guest must not use
   `ebpf_perf`, and the proxy must equal `llcmr` in every sample. When
   the guest image has no compiler, the step can pipe in a binary built
   for the guest (`INTP_GUEST_BIN`, with `INTP_GUEST_ENV` for its
   environment).

## Pin

intp 0.10.1 is synced with across-intp **`e4b0e4cce1b2`**, the commit of the
signed tag `v0.2.6`. It ports decision 1 to v2 and v2.1 (D29, first
tagged in `v0.2.5`) and ADR-0020's ctxsw amplification test to v3.2 and
v3.3 (D30). Apart from that test, v3.3 and the harness are unchanged
since `v0.2.4` (`git diff a45ebefa291a e4b0e4cce1b2 --
variants/v3.3-ebpf-core-cgroup bench` changes only
`tests/integration/test-no-ctxsw-amplification.sh`), so the audit and
divergences of [ADR-0018](0018-resync-across-intp-v0.2.4.md) stand.

## Not changed

- **The eBPF `llcmr` sampling periods** (1000 for the LL events, 100 000
  for the architectural fallback) stay, for parity with v3.3 (gate
  step 5). On bare metal the same quantization exists at low rates, 100
  times finer, and AUTO still chooses `ebpf_perf` there.
- **The proxy's clamp at 99** stays ([ADR-0018](0018-resync-across-intp-v0.2.4.md) §4).

## Consequences

- **`llcocc` on hosts without resctrl changes.** Inside or outside a
  guest, it now equals `llcmr`. Through 0.10.0 it was noise around
  ratios of a few events, so discard anything computed from it.
- **In a guest, AUTO's `llcmr` uses a counting backend:**
  `perf_hwcache` (system or PID scope) or the `cgroup` backend.
- **across-intp gets the proxy fix in v2 and v2.1** (`v0.2.5`), the
  only variants that have the proxy. v0 is the frozen original and is not touched.
  The VM defer has no counterpart there, because across-intp has no
  AUTO engine. The v3.3 quantization in a guest is recorded there as a
  finding.
- **In-guest cache stressors size themselves from the virtual
  topology.** An experiment that loads the LLC from inside a guest
  should set the buffer size explicitly or give the guest the host's
  cache topology (QEMU `host-cache-info=on`).
