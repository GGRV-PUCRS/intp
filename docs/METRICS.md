# Metrics

`intp` collects **seven core metrics** that, taken together, describe
how a workload competes for shared hardware on a Linux host. The set
is the one settled on by Xavier & De Rose in the original IntP paper
(SBAC-PAD 2022) after a longer empirical exploration, lightly updated
to track kernel evolution and to harmonise across variants.

This document is the canonical, slim reference. The deep, line-by-line
walkthrough — kernel probes, normalisation formulas, hardware
constants, kernel-version specifics — lives in
[`across-intp/docs/METRICS-DEEP-DIVE.md`](https://github.com/GGRV-PUCRS/across-intp/blob/main/docs/METRICS-DEEP-DIVE.md)
and [`across-intp/METRICS-ALIGNMENT.md`](https://github.com/GGRV-PUCRS/across-intp/blob/main/METRICS-ALIGNMENT.md).
Treat those as the source of truth; this document is the index.

---

## The seven metrics, at a glance

| Metric     | Unit | What it measures                                                       | Stable-ABI backend                 | eBPF-accelerated? |
| ---------- | ---- | ---------------------------------------------------------------------- | ---------------------------------- | :---------------: |
| **netp**   | %    | Network traffic (TX + RX) as a share of the link speed (see below).    | `/sys/class/net/` byte counters    | yes               |
| **nets**   | %    | Kernel network-stack service time (softirq NET_RX/NET_TX).             | `/proc/softirqs` + `/proc/stat`    | yes               |
| **blk**    | %    | Block I/O utilization (see semantic models below).                     | `/proc/diskstats` `io_ticks`       | yes               |
| **mbw**    | %    | Memory bandwidth (LLC ↔ DRAM, all channels) as a share of the peak.    | uncore IMC / DF / CMN → resctrl    | no                |
| **llcmr**  | %    | LLC miss ratio (misses / references).                                  | `perf_event_open` HW_CACHE / raw   | yes               |
| **llcocc** | %    | LLC occupancy / total LLC, via Intel RDT or vendor analogue.           | `/sys/fs/resctrl/mon_groups/…`     | no                |
| **cpu**    | %    | CPU utilisation (busy share, system / per-PID / per-cgroup).           | `/proc/stat` family or `cpu.stat`  | yes               |

Each metric is rendered as integer percent for the legacy TSV output
and carried as a fractional double in `[0.0, 1.0]` in the C API,
JSON-Lines, and Prometheus surfaces (ADR-0010). Plugins are free to
publish in their natural unit; the schema descriptor records it.

---

## Why these seven (and no others, in core)

Each one closes a specific blind spot that `top`, `sar`, `iostat`,
`perf stat`, or cgroup accounting alone cannot fill:

- **`cpu`** is the baseline against which the other six are read. A
  workload at `cpu=80` and `mbw=10` is CPU-bound; same workload at
  `cpu=80` and `mbw=85` is bandwidth-bound; same workload at `cpu=20`
  and `llcocc=95` is the noisy neighbour you were looking for.
- **`netp` vs `nets`** separates wire-level saturation from kernel-
  side packet handling. A NIC running at 95% with low `nets` means
  the network is the bottleneck *for the application*; high `nets`
  with moderate `netp` means the kernel is paying for traffic the
  application never explicitly asked about (incoming SYN floods,
  noisy neighbours).
- **`blk`** is the disk-side counterpart of `nets`: how much of the
  block layer's queue capacity is in use.
- **`mbw` and `llcmr` and `llcocc`** are the three faces of the
  memory subsystem: bandwidth saturation (LLC↔DRAM), how often a
  request paid the full DRAM round-trip, and *who is sitting in the
  cache right now*. They differ from load to load: a streaming
  workload has high `mbw`, `llcmr` and `llcocc`, because its data
  passes through the whole cache; one that reads memory at random has
  high `llcmr` and `llcocc` but little `mbw`; one whose data fits in
  the cache has high `llcocc` and neither of the others. Together they
  diagnose memory-subsystem contention.

Anything beyond these seven — GPU SM occupancy, database lock-wait,
vector-index recall under load, application request-queue depth — is
a *plugin-defined metric* (see [PLUGINS.md](PLUGINS.md)), not a core
metric. Adding a new core metric needs an ADR and very strong
justification.

---

## Backend selection per metric

Every metric has an ordered chain of backends. Each backend belongs to
one of the two across-intp variants intp is built from: the
**stable-ABI** lineage (pure C over `/proc`, `/sys`, cgroup files and
`perf_event_open`; across-intp **v2.1**) or the **eBPF** lineage
(in-kernel aggregation with CO-RE; across-intp **v3.3**). The resctrl
backends belong to both, because v2.1 and v3.3 read RDT the same way.
`--list-backends` prints each candidate's lineage, the one selected,
and, for the core metrics, why every other candidate was rejected.
`--print-schema` gives the selection as JSON (`engine`, `backend` and,
for the core metrics, `model` and `rejected`), without the lineage.

### How a backend is chosen

For each core metric, in chain order, the first candidate that passes
all of these is bound:

1. **Built in.** `-Dwith_ebpf=disabled` compiles the eBPF lineage out.
2. **Not disabled** by `--disable-backend`.
3. **Allowed by the engine** (`--engine`, below).
4. **Not deferring** (`auto` engine only). An eBPF backend steps aside,
   with the reason recorded, when it would change what is measured:
   - for a PID target (`-p`, `--pids`, `--comm`), `cpu`, `llcmr` and
     `netp`: the BPF programs attribute per cgroup or system-wide only,
     so the per-PID stable backend keeps the target's scope. `nets` and
     `blk` have no per-PID backend in either lineage and stay eBPF;
   - for any other target, `cpu`: `cgroup` (cpu.stat) or
     `procfs_system` read the kernel's runtime accounting without a BPF
     program, so they are used. Until 0.10.0 the eBPF reading credited
     on-CPU time only when a task was switched out, so a CPU-bound task
     that was rarely switched out was under-counted (inside KVM guests,
     JSA §6.1.2, and on bare metal under lazy preemption); it now sums
     `sched_stat_runtime`, the same accounting;
   - inside a virtual machine, `llcmr`: the eBPF one counts by overflow
     and reads 0 at a low rate of events (ADR-0019).
5. **Probe passes** on this host (capabilities, kernel, PMU, files).
6. **Init succeeds**; otherwise selection falls through to the next
   candidate that passes 2–5.

A metric with no candidate left reads unavailable, never zero.
`--force-backend metric:id` binds a named backend directly, skipping
steps 3 and 4 (the probe still has to pass). The portable metrics are
chosen in the same way, except that `--disable-backend` and
`--disable-metric` do not reach them, and that under `auto` their eBPF
backends step aside for a PID target even when forced.

### Chains

Core metrics (`--list-backends` order; lineage in brackets):

| Metric | Candidates                                                                                     |
| ------ | ---------------------------------------------------------------------------------------------- |
| netp   | `ebpf_bytes` [ebpf] → `tap` (VM) → `cgroup` (netns) → `sysfs` → `procfs`                       |
| nets   | `ebpf_softirq` [ebpf] → `procfs_softirq` → `procfs_throughput`                                 |
| blk    | `ebpf_svctm` [ebpf] → `cgroup` (io.stat) → `diskstats` (io_ticks) → `sysfs`                    |
| mbw    | `perf_uncore_imc` → `perf_amd_df` → `perf_arm_cmn` → `resctrl_mbm` [both]                      |
| llcmr  | `ebpf_perf` [ebpf] → `cgroup` (perf cgroup mode) → `perf_hwcache` → `perf_raw`                 |
| llcocc | `resctrl` [both] → `proxy_from_miss_ratio`                                                     |
| cpu    | `ebpf_sched` [ebpf] → `cgroup` (cpu.stat) → `procfs_pid` → `procfs_system`                     |

Portable metrics (`--experimental --portable-metrics`, ADR-0009/0013):

| Metric         | Candidates                                                                     |
| -------------- | ------------------------------------------------------------------------------ |
| schedlat       | `ebpf_schedlat` [ebpf] → `schedstat_pid` (per thread) → `psi_cpu_cgroup` → `psi_cpu_system` |
| psi_mem        | `psi_mem_cgroup` [both] → `psi_mem_system` [both]                              |
| membw_est      | `membw_cgroup` → `perf_hwcache` → `ebpf_llc_misses` [ebpf]                     |
| psi_io         | `psi_io_cgroup` [both] → `psi_io_system` [both]                                |
| schedthr       | `cpu.stat` [both] (cgroup targets only; the limit of that cgroup, not of those below it) |
| steal          | `proc_stat` [both]                                                             |
| psp            | `ebpf_psp` [ebpf] → `nonvol_ctxt_pid` (per thread)                             |
| idle_preempt   | `ebpf_idle_preempt` [ebpf] → `unavailable` (no stable-ABI source exists)       |

Unmarked candidates are stable-ABI. `membw_est` is the one chain that
prefers the stable lineage: on network-heavy targets the per-packet
eBPF hooks charge their own cache misses to the target cgroup, and the
eBPF estimate reads several times the C one (across-intp C31; JSA
§6.2.3).

### Engines

`--engine` restricts every chain to one lineage, so a single intp
binary can stand in for either research variant, except for the readings
that intp has corrected and the variant has not yet
([SYNC.md](../SYNC.md)):

| Engine            | Runs                                           | Reproduces        |
| ----------------- | ---------------------------------------------- | ----------------- |
| `auto` (default)  | eBPF where it probes and keeps scope, else C   | the hybrid        |
| `stable` (`c`)    | stable-ABI backends and the shared resctrl ones | across-intp v2.1  |
| `ebpf` (`v3.3`)   | eBPF backends and the shared ones              | across-intp v3.3  |

Under `stable` or `ebpf` a metric the lineage cannot serve reads
unavailable instead of borrowing from the other: `--engine=ebpf` gives
`mbw` and `llcocc` only through resctrl (no uncore counters, no
miss-ratio proxy), `schedlat` only from BPF, and `idle_preempt` has a
value; `--engine=stable` leaves `idle_preempt` unavailable, as v2.1
does. `--engine=ebpf` exits with status 2 when eBPF cannot load, so a
campaign never records a run of unavailable readings by accident. The
deferral rules apply to `auto` only: `--engine=ebpf` with a PID target
measures system-wide, except `mbw` and `llcocc`, which resctrl still
reads for the process. v3.3 is the per-cgroup variant: without a cgroup
target it reads 0 for every cgroup-scoped column, while
`--engine=ebpf` reads the host-wide counters there (as v3.2, its
system-wide counterpart, does). Compare `--engine=ebpf` with v3.3 on a
cgroup target. Per-cgroup `blk` charges a request to its owner cgroup
when the target has its own io controller, and otherwise to the
submitting task (ADR-0015); `--print-schema` reports which as
`attribution` (`request_owner` or `submitter`). v3.3 follows the same
rule since across-intp v0.2.3 (ADR-0017); earlier v3.3 releases
charged the task current at completion, which runs in interrupt
context.

For finer control, `--force-backend` picks a backend per metric from
either lineage, core or portable, and overrides the engine for that
metric. This is meant for benchmarking and cross-variant comparisons;
the default `auto` is the right choice for monitoring:

```bash
sudo intp --engine=stable --force-backend blk:diskstats \
     --experimental --portable-metrics --force-backend schedlat:ebpf_schedlat \
     -c /sys/fs/cgroup/system.slice/docker-ID.scope
```

## Semantic models (ADR-0010)

Two backends of the same metric can measure different latent
quantities; the selected backend's **model** is declared in
`--print-schema` and fidelity comparisons are valid only within a
model family:

- **netp** divides the traffic by the speed of the default-route
  interface, or 1 Gbit/s when the kernel reports none (a virtual
  interface). For the whole host it adds the traffic of every interface
  except `lo`, so on a container host the bytes that cross a veth pair,
  a bridge and the NIC count more than once. `--iface` picks the
  interface whose speed is used, and for the whole host with the `sysfs`
  and `procfs` backends also the only one counted. For a target in
  network namespaces of its own, the `cgroup` backend adds the traffic
  of each namespace once, also that of processes outside the target.
  With `--target-vm` it is the traffic of the interface of that name in
  `/sys/class/net`, and unavailable while there is none. An interface
  that appears while intp runs, or that is back after a sample without
  it, counts from its second sample on. A target whose interfaces are
  all new, as after the restart of a container, has no `netp` in the
  first one. When the counters could not be read for some samples, the
  next value is the mean since the last reading. A target with a process
  in the namespace of intp, or one that `/proc` hides, gets the host's
  traffic (`scope` is `system`), unless eBPF counts it per cgroup. When
  such a process joins later, `netp` is unavailable while it is there.
- **blk** has three declared models: `svctm_busy_fraction` (canonical
  — Σ per-request service time / interval, queue-depth aware),
  `io_ticks_util` (the pure-C fallback — "device had ≥ 1 outstanding
  I/O", saturates on parallel NVMe and can read the same disk
  activity *opposite* to svctm), and `cgroup_io_throughput` (io.stat
  bytes over a fixed ceiling for the kind of disk: 3500 MB/s for NVMe,
  550 for another SSD, 180 for a hard disk, 500 when the kind is unknown,
  or `--disk-bw-max-bps`). Without `--disk`, `io_ticks_util` is the sum
  over all disks: two that are each busy half of the time read 99 %. It
  leaves out the disks whose name ends in a digit, except NVMe and MMC
  ones, so `rbd0` and `nbd0` need `--disk`. It reads 0 for a disk whose
  `queue/iostats` in sysfs is 0, the default for `pmem` disks, because the
  kernel then counts nothing. The first stops at 100 % and the other two at
  99 %, so none of them tells a full device from an overloaded one. The
  campaign behind this split is in across-intp `METRICS-ALIGNMENT.md`.
- **nets** per-cgroup exists only as the eBPF byte-share proxy
  (`softirq_byteshare_proxy`) — divergent **by design** from the
  system-wide softirq figure; parity tooling exempts it. Without eBPF a
  cgroup's `nets` is the host-wide figure.
- **llcocc** divides by the size of all last-level caches of the host (or
  `--llc-size-bytes`), so a load confined to one socket of a two-socket
  host reads at most 50 %.
- **llcocc**'s `proxy_from_miss_ratio` fallback repeats the `llcmr`
  value of the same sample. It is directional only, never comparable to
  occupancy bytes, and never counted as RDT coverage. The samples do not
  mark it: read `backend` in `--print-schema`. Through 0.10.0 it read the
  `llcmr` counters a second time and measured only the microseconds since
  `llcmr` had read them, so discard proxy values from earlier releases
  (ADR-0019).
- **llcmr** reports its counter family as `event_family` in
  `--print-schema`: `ll_read` (LLC-loads / LLC-load-misses, the
  canonical host reading), `vendor_raw` (vendor raw codes), or
  `arch_cache_refs` — the architectural cache-references/misses a KVM
  guest falls back to when its vPMU refuses the LL-read events. Readings
  on that family rank workloads but are not comparable with a host
  `llcmr` value. On that family the eBPF backend counts one
  overflow per 100 000 events per CPU, so a short sample at a low rate
  reads 0; under `--engine=auto` a guest therefore reads `llcmr` from
  a counting backend (ADR-0019).
- **mbw** is a share of a detected ceiling: the populated memory
  channels of every socket x configured MT/s x 8 B. The channels come
  from EDAC, else from the DIMMs dmidecode lists (capped at the
  uncore_imc boxes of every socket), else from the uncore_imc boxes;
  the numerator covers every socket too. `--print-schema` shows `ceiling_bps`,
  `ceiling_source` and `ceiling_fallback`. When dmidecode is not
  installed, cannot run (no root) or reports no speed, the speed defaults
  to DDR4 2400 MT/s, which can understate a DDR5 host several times;
  `ceiling_fallback` is then `true`. Pass `--mem-bw-max-bps` for absolute
  claims.
  On Intel the `perf_uncore_imc` backend encodes CAS_COUNT
  from the kernel's `cas_count_read`/`cas_count_write` aliases, or the
  per-sub-channel `cas_count_{read,write}_sch{0,1}` aliases on Granite
  Rapids and Sierra Forest (`event_encoding: imc_sysfs_alias` in
  `--print-schema`). A PMU with no `cas_count` alias gets the fixed
  Skylake-SP encoding (`imc_fixed_skx`), which matches the kernel only on
  Skylake-SP and older servers
  (ADR-0016). A cgroup or PID target's `mbw` always comes from
  `resctrl_mbm`, since the uncore backends cannot attribute bandwidth,
  and MBM charges traffic to the RMID of the core that issued it.
  Copies offloaded to a device carry none: on a 2x Xeon Silver 4514Y
  host, a cgroup copying 27.8 GB/s through the Data Streaming
  Accelerator from user space read `mbw` 0 while the system IMC read
  56 GB/s, and MBM summed over the host missed it too. Only the
  system-wide IMC reading sees that traffic (across-intp D28; kernel
  users of the accelerators, such as zswap compression, were not
  tested).

Units: the C API/JSONL/Prometheus carry ratios [0,1]; `tsv-legacy-v1`
renders integer percent (the frozen IADA contract). Canonical formula
derivations live in across-intp `docs/METRICS-DEEP-DIVE.md` at the
pinned commit (see [SYNC.md](../SYNC.md)).

### Claim classes

What a reading supports depends on the metric, as established by the
SBAC-PAD 2026 campaign:

| Metric | Strongest claim |
| --- | --- |
| `cpu` | absolute |
| `llcmr` | directional (rank agreement across variants, not equal values) |
| `mbw`, `llcocc` | not independently verifiable per task: resctrl gives one RMID per monitoring group, so no second instrument can read the same group at the same time |
| `blk` | within one semantic model only (see above) |
| `netp`, `nets` | per the model declared in `--print-schema` |

### Availability inside a KVM guest

Without RDT or a full vPMU in the guest, intp reports what it cannot
measure instead of emitting zeros:

| Metric | In a KVM guest |
| --- | --- |
| `cpu` | available; under `--engine=auto` from cpu.stat or procfs, as on bare metal (`--force-backend cpu:ebpf_sched` picks the eBPF one) |
| `llcmr` | degraded: `arch_cache_refs` family, directional only; under `--engine=auto` from `perf_hwcache` or the `cgroup` backend, which count the events exactly (ADR-0019) |
| `llcocc` | proxy: repeats `llcmr`, directional only; unavailable under `--engine=ebpf`, as in v3.3 |
| `mbw` | unavailable (no resctrl MBM) |
| `netp`, `nets`, `blk` | available, measuring the guest's virtual devices |

The experimental portable set (`--experimental --portable-metrics`,
[PLUGINS.md](PLUGINS.md)) exists for this case: seven of its eight
signals need no PMU and stay observable inside a guest (`idle_preempt`
needs eBPF, `schedthr` a cgroup target). `membw_est` counts cache misses,
so it needs a virtual PMU and is unavailable without one.

Cache stressors run inside a guest size their buffers from the virtual
topology, not the host's. QEMU's `-cpu host` advertises a 16 MiB L3
unless `host-cache-info=on` is set, so `stress-ng --cache` in a guest
can fit in the physical L3 and barely miss while the same command on
the host misses heavily. Set the buffer size (`--cache-size`) when a
guest workload must load the LLC.

---

## Cross-vendor portability

| Vendor           | `mbw`, whole host                         | `mbw`, process or cgroup | `llcocc`                                 |
| ---------------- | ----------------------------------------- | ------------------------ | ---------------------------------------- |
| Intel (Skylake+) | uncore IMC `cas_count_read/write`         | resctrl MBM              | resctrl `llc_occupancy` (CMT)            |
| AMD (Rome+)      | `amd_df` PMU, DRAM data beats             | resctrl MBM              | resctrl `llc_occupancy` (AMD L3 monitor) |
| ARM Neoverse     | `arm_cmn` PMU, traffic of the home nodes  | MPAM through resctrl     | MPAM through resctrl                     |

The whole host falls back to resctrl too when the uncore PMU cannot be
used. Without either source `mbw` is reported as unavailable, not as
zero, and `llcocc` repeats `llcmr` (see above). `llcmr` does not depend
on the vendor: it uses the kernel's generic last-level cache events (read
accesses and read misses) and, where they do not open, the generic
cache-references and cache-misses or raw codes of the vendor.

`src/core/detect.c` probes the hardware when intp starts, and
`intp --list-backends` prints what it found.

The full hardware compatibility matrix is in
[`across-intp/docs/HARDWARE-COMPATIBILITY.md`](https://github.com/GGRV-PUCRS/across-intp/blob/main/docs/HARDWARE-COMPATIBILITY.md).

---

## Sampling cadence and PID attribution

- Default sampling interval: **1 s** (matches the original IntP paper).
  `--interval` changes it. intp accepts intervals from 1 ms, but those
  below 100 ms have not been validated.
- **System-wide** mode: `intp` (no target). Aggregates across all
  PIDs; uses `/proc/stat`, system-wide `perf_event_open`, root
  resctrl monitor.
- **Per-PID** mode: `intp -p <pid>`, `--pids a,b,c` or `--comm name`.
  Uses `/proc/<pid>/stat`, `perf_event_open` on each thread, and one
  resctrl `mon_group` for the target. `cpu`, `llcmr`, `mbw`/`llcocc`
  (resctrl) and `netp` (when the process has its own network namespace)
  are per-PID; `nets` and `blk` have no per-PID source and are
  host-wide. The BPF programs attribute per cgroup or host-wide only, so
  under `--engine=auto` the eBPF `cpu`, `llcmr` and `netp` backends step
  aside for the per-PID ones. `llcmr` and the portable `membw_est`,
  `schedlat` and `psp` read every thread of the target
  (`/proc/<pid>/task`), not only the process leader. Through 0.10.2
  `llcmr` and `membw_est` counted the leader and what it created after
  intp started, so a process whose worker threads were already running
  could read 0. The two counters and the resctrl group also follow the
  threads and processes that the target creates later, but a thread
  created while intp opens the counters can be missed. Child processes
  that already run when intp starts count only in `mbw` and `llcocc`,
  and `cpu` counts no child at all, so a parent whose children do the
  work can read a high `mbw` next to a `cpu` of 0: measure its cgroup,
  or name the children in `--pids` too. A process that the list names
  twice, or by the ID of one of its threads, counts once. A target that
  does not exist is an error; through 0.10.2 intp measured the whole
  host instead, or read 0. Of a list, only the missing processes are
  left out, with a message. A process that `/proc` hides from the user
  (`hidepid`) is an error too, since no backend can read it.
- **Per-cgroup** mode: `intp -c /sys/fs/cgroup/<path>` (alias
  `--target-container`). Uses cgroup-aware `perf_event_open` and a
  shared resctrl group for the target. The PID set is read over the
  whole cgroup subtree, so container layouts whose top cgroup holds no
  processes (Incus `.lxc`, systemd `init.scope`) are attributed to the
  container rather than falling back to system-wide counting. What a
  member started and has moved to another cgroup, such as a login
  session of `sshd`, does not count. The exception is `llcmr` and
  `membw_est` without root at `perf_event_paranoid` 1, which follow what
  the cgroup starts after intp wherever it goes. The portable `schedlat`
  and `psp` re-read `cgroup.threads` over the subtree every interval, so
  threads created after start are counted.
- **Cadence:** low-rate event counts and miss-derived signals under CPU
  oversubscription lose fidelity at multi-second intervals; keep the
  interval at or below 1 s when those metrics matter.
- **Attach order and `llcocc`:** for a PID or cgroup target, the L3
  charges a line to the monitoring group that brought it in, and a later
  hit does not move the charge (kernel documentation of resctrl, "Notes
  on cache occupancy monitoring and control"). Data that was already in
  the L3 when intp started is therefore not counted until it is replaced.
  How much is missing depends on the load. On a 2x Xeon Silver 4514Y
  host, a stress-ng load that only reads 20 MB in the L3 showed `llcocc`
  24 to 30 % with intp started first and 1 to 8 % with intp started after
  it; one that reads and writes 16 MB showed 29 % and 24 %. A load that misses
  the cache replaces its lines and is counted within the first sample.
  To measure one that lives in the cache, start intp first and then the
  load, from a process that is already in the cgroup (a container's
  shell, for example): what it forks inherits the monitoring group. An
  empty cgroup is not enough. intp enrols a task that enters from
  outside at its next sample, after the task has filled the cache.
- **Sharing the PMU:** on that host a CPU can count four of the events
  behind `llcmr` and `membw_est` at once, and intp uses three. When
  `perf` or another profiler counts the same events on the target, the
  kernel makes them take turns. `llcmr` hardly moves, because both of its
  counts lose the same share, but `membw_est` reads low: by 20 % with one
  more pair of events.

The per-PID resctrl plumbing is the trickiest part because resctrl
groups are mutually exclusive — a task can be in exactly one
`mon_group` at a time. `intp` creates its own `mon_group` for the
target and puts the target's tasks in it at the start (for a process,
those of its descendants too). For a cgroup it adds the threads that
joined and gives back those that left, at every sample. It tears the group
down on exit, and reaps groups left behind by a crashed run.

The group of `intp` belongs to the default control group, and the kernel
lets no thread of another one in. For a target that has a thread in a
control group of its own (cache or memory bandwidth allocation), `mbw` is
therefore unavailable and `llcocc` is the `llcmr` proxy, with a message.

---

## Comparing tenants: filesystem and swap

Settings outside intp change what it reads for a tenant that writes
files or reaches its memory limit: the filesystem under the tenant's
scratch files, and how the tenant's cgroup handles memory pressure (its
swap limit and, for a pod, its OOM policy). Container engines choose
these, and each chooses differently, so two deployments of one workload
can differ in their readings for reasons that are not the deployment.
Check them before comparing tenants. The measurements behind this
section are in across-intp decisions C43 and C44
([SYNC.md](../SYNC.md)).

**The filesystem decides whether a file-writing workload is disk-bound
or memory-bound.** On ext4, a file truncated to zero and written again
is flushed to disk when it is closed (`auto_da_alloc`, on by default).
btrfs has no such flush, and the data can live and die in the page
cache. On a 2x Xeon Silver 4514Y host, intp read `blk` 100 % for a
stress-ng `--hdd` stressor with its files on ext4, and 0 with them on
btrfs, where the stressor loaded memory bandwidth instead. Without a
mounted volume, a container writes into its engine's storage: overlayfs
over the filesystem that holds `/var/lib/docker` (or podman's storage),
or the Incus storage pool (btrfs, zfs, lvm or a directory). On that
host the engines' storage sat
on a btrfs root while bare-metal runs wrote to an ext4 data partition,
and that alone separated bare metal from the containers. Put each
tenant's scratch files on the same filesystem in every environment you
compare, for example a bind-mounted host directory, and record which
filesystem it is.

**Engines set swap differently.** Docker and podman give a container
started with `--memory X` as much swap again (`memory.swap.max = X`).
Incus 6.0 writes `memory.swap.max = 0`, even with
`limits.memory.swap=true`. The kubelet's default `NoSwap` gives pods
none, and `LimitedSwap` gives swap only to Burstable pods, so a pod with
limits alone gets none either. A cgroup you create yourself has no swap
limit (`max`). At its memory limit, a tenant without swap evicts its own
file pages and reads them back from disk. intp reports that as disk and
memory-bandwidth load of the tenant: the reading is right, but the
cause is the limit, not the application.

**A pod loses its whole container at the first OOM kill.** The kubelet
sets `memory.oom.group = 1` on a pod's container cgroup, so the kernel's
first OOM kill takes every process in it. Docker, podman, Incus and a
bare cgroup leave it at 0 and lose one process. On the same host, a
memory-bound stressor's pod died about 11 s into its run, and intp
spent the rest of the window measuring an empty tenant.

Read `memory.max`, `memory.swap.max` and `memory.oom.group` in each
tenant's cgroup before interpreting its readings, and set the same
values where you compare engines: `--memory-swap` for docker and podman,
`lxc.cgroup2.memory.swap.max` through `raw.lxc` for Incus, and for a
pod, `memory.oom.group = 0` and the swap limit written into its
container's cgroup once it runs. The pod's own cgroup above it has no
swap limit, so the container's applies, and the kubelet does not rewrite
either file. With both set, the pod above ran to the end and read `blk`
7, `mbw` 14 and `cpu` 12, as docker did. The kubelet's
`singleProcessOOMKill: true` covers the OOM part only, for every pod on
the node, and not the swap. Compare the `memory.max` values themselves,
not the strings you passed: Kubernetes reads `41G` as 41 x 10^9 bytes
(`41Gi` is 41 GiB), while docker and podman read `41g` as 41 GiB, so the
same number gives a pod 7 % less memory.

**Past memory plus swap, a system container can stall.** Equal swap
limits hold only while the host's swap device has room. Once memory and
swap are both exhausted, an application container (docker, podman, or a
pod set as above) or a bare cgroup, which runs only the workload, has no
other file pages to give up, and the OOM killer ends a process. A system
container (Incus, LXC) runs its own init and daemons inside the same
limit. The limit keeps evicting their file pages, they read them back
from disk, and the kernel counts that as reclaim progress and defers the
OOM killer. On that host, 4 of 8 such Incus runs stalled 27 to 56 s in:
from then on intp read `blk` 100 % and `mbw` 0, the host read at the
disk's speed (1.1 to 1.2 GB/s), and the workload made no progress. intp
was measuring a stalled tenant, not the workload. The other runs read 18
to 97 MB/s and `blk` 7 to 10 %, close to docker, and none of 16
bare-metal and docker runs stalled. Which outcome a run gets is chance,
and averaged over a run a stall looks like heavy disk load of the
application. This is a property of the engine, not a setting to match:
size a memory-bound workload to fit in memory plus swap.

**Know the host's ext4 mode.** An ext4 mounted `noauto_da_alloc` does
not flush at close, and behaves like btrfs for the pattern above.
Check the mount options of the filesystem under each tenant's files
(`findmnt -T <dir>`).

---

## Cross-variant equivalence (heritage from `across-intp`)

The metric definitions above are the *aligned* ones documented in
[`across-intp/METRICS-ALIGNMENT.md`](https://github.com/GGRV-PUCRS/across-intp/blob/main/METRICS-ALIGNMENT.md).
That file documents the small patches applied across variants to
harmonise post-kernel-6.8 behaviour:

- All variants standardised on softirq tracepoints (vec=2, vec=3) for
  `nets`, replacing the older `__napi_schedule_irqoff` probe that
  broke on kernel 6.8 / veth.
- v0/v0.1/v1 retain the original ~100× amplification on `blk` for
  bit-for-bit fidelity with the 2022 paper; v1.1/v3/v3.1 use the
  modernised `svctm_sum / interval`. v2 uses `io_ticks` (no
  queue-depth signal). `intp`'s eBPF backend reproduces the
  v3-style queue-depth integration.
- Hardware constants (NIC speed, DRAM bandwidth, LLC size) are
  **autodetected** in `intp` (`src/core/detect.c`); v0's hardcoded
  constants are documented but not used.

`tests/regression/` ports the cross-variant equivalence harness from
`across-intp/shared/validate-cross-variant.sh` so we can keep the
alignment honest as the codebase evolves.

---

## What about plugin-defined metrics?

Plugins publish their metrics under their own schema namespace
(`gpu.nvidia.*`, `db.postgres.*`, `app.<service>.*`) and are
documented in their own `README.md`. The plugin loader merges them
into the same `intp_sample` stream as the seven core metrics, so
downstream consumers see them through the same interface.

See [PLUGINS.md](PLUGINS.md) for the metric-provider plugin contract.
