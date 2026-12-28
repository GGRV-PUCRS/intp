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
| **netp**   | %    | Network traffic (TX + RX) as a share of the link speed (see below).    | `/proc/net/dev` byte counters      | yes               |
| **nets**   | %    | Kernel network-stack service time (softirq NET_RX/NET_TX).             | `/proc/softirqs` + `/proc/stat`    | yes               |
| **blk**    | %    | Block I/O utilization (see semantic models below).                     | `/proc/diskstats` `io_ticks`       | yes               |
| **mbw**    | %    | Memory bandwidth (LLC ↔ DRAM, all channels) as a share of the peak.    | uncore IMC / DF / CMN → resctrl    | no                |
| **llcmr**  | %    | LLC miss ratio (misses / references, [see below](#effect-on-the-load)) | `perf_event_open` HW_CACHE / raw   | no                |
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
- **`blk`** is the disk-side counterpart of `nets`: the time that the
  disks spend on requests. 100 % is one request at every moment, which is
  not the limit of an SSD or of several disks (see
  [below](#semantic-models-adr-0010)).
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
(in-kernel aggregation with CO-RE; across-intp **v3.3**). Two groups
belong to both: the resctrl backends, because v2.1 and v3.3 read RDT the
same way, and the perf backends of `llcmr` and `membw_est`, because a count
of cache events needs no BPF program
([ADR-0021](design/0021-count-llc-events.md)).
`--list-backends` prints each candidate's lineage, the one selected,
and, for the core metrics, why every other candidate was rejected.
`--print-schema` gives the selection as JSON (`engine`, `backend`, `scope`
and, for the core metrics, `model` and `rejected`), without the lineage.

### How a backend is chosen

For each core metric, in chain order, the first candidate that passes
all of these is bound:

1. **Built in.** `-Dwith_ebpf=disabled` compiles the eBPF lineage out.
2. **Not disabled** by `--disable-backend`.
3. **Allowed by the engine** (`--engine`, below).
4. **Not deferring** (`auto` engine only). An eBPF backend steps aside,
   with the reason recorded, when it would change what is measured:
   - for a PID target (`-p`, `--pids`, `--comm`), `cpu` and `netp`: the
     BPF programs attribute per cgroup or system-wide only, so the
     per-PID stable backend keeps the target's scope. `nets` and
     `blk` have no per-PID backend in either lineage and stay eBPF;
   - for any other target, `cpu`: `cgroup` (cpu.stat) has the run time
     of the tasks, and `procfs_system` goes by the idle time, both as
     the kernel measures them, without a BPF program, so they are used.
     Until 0.10.0 the eBPF reading credited
     on-CPU time only when a task was switched out, so a CPU-bound task
     that was rarely switched out was under-counted (inside KVM guests,
     JSA §6.1.2, and on bare metal under lazy preemption); it now sums
     `sched_stat_runtime`, the run time of the tasks (before Linux 5.16
     without that of real-time ones).
5. **Probe passes** on this host (capabilities, kernel, PMU, files).
6. **Init succeeds**; otherwise selection falls through to the next
   candidate that passes 2–5.

A metric with no candidate left reads unavailable, never zero.
`--force-backend metric:id` binds a named backend directly, skipping
steps 3 and 4 (the probe still has to pass). When that backend is
disabled, fails its probe or does not start, intp says so and chooses as
usual. The portable metrics are chosen in the same way, except that under
`auto` their eBPF backends step aside for a PID target even when forced.

### Chains

Core metrics (`--list-backends` order; lineage in brackets):

| Metric | Candidates                                                                                     |
| ------ | ---------------------------------------------------------------------------------------------- |
| netp   | `ebpf_bytes` [ebpf] → `tap` (VM) → `cgroup` (netns) → `procfs` → `sysfs`                       |
| nets   | `ebpf_softirq` [ebpf] → `procfs_softirq` → `procfs_throughput`                                 |
| blk    | `ebpf_svctm` [ebpf] → `cgroup` (io.stat) → `diskstats` (io_ticks) → `sysfs`                    |
| mbw    | `perf_uncore_imc` → `perf_amd_df` → `perf_arm_cmn` → `resctrl_mbm` [both]                      |
| llcmr  | `cgroup` (perf cgroup mode) [both] → `perf_hwcache` [both] → `perf_raw`                        |
| llcocc | `resctrl` [both] → `proxy_from_miss_ratio`                                                     |
| cpu    | `ebpf_sched` [ebpf] → `cgroup` (cpu.stat) → `procfs_pid` → `procfs_system`                     |

Portable metrics (`--experimental --portable-metrics`, ADR-0009/0013):

| Metric         | Candidates                                                                     |
| -------------- | ------------------------------------------------------------------------------ |
| schedlat       | `ebpf_schedlat` [ebpf] → `schedstat_pid` (per thread) → `psi_cpu_cgroup` → `psi_cpu_system` |
| psi_mem        | `psi_mem_cgroup` [both] → `psi_mem_system` [both]                              |
| membw_est      | `membw_cgroup` [both] → `perf_hwcache` [both]                                  |
| psi_io         | `psi_io_cgroup` [both] → `psi_io_system` [both]                                |
| schedthr       | `cpu.stat` [both] (cgroup targets only; the limit of that cgroup, not of those below it; the time of all its CPUs together, up to 100 %) |
| steal          | `proc_stat` [both]                                                             |
| psp            | `ebpf_psp` [ebpf] → `nonvol_ctxt_pid` (per thread)                             |
| idle_preempt   | `ebpf_idle_preempt` [ebpf] → `unavailable` (no stable-ABI source exists)       |

Unmarked candidates are stable-ABI.

### Effect on the load

Measuring can change a network load. The counts of intp are right, but they
are those of the changed load. The load that was tested
([ADR-0021](design/0021-count-llc-events.md)), 16 pairs of processes that
exchange data over the loopback interface, has an `llcmr` of 30 to 33 %
without intp, depending on the set of runs. In the same set, with the cgroup
of the load as the target, intp read 3 to 5 percentage points less by
default, and 6 to 8 less with `--engine=stable` and the portable metrics.
The load also moved 7 to 13 % less data from and to memory, so `mbw` read
lower as well, and `membw_est` by 10 to 18 %.

The load can also hold less of the L3, and `llcocc` then reads lower. This
did not happen with the load on 16 CPUs, as in the runs above. With the load
on all 32 CPUs of one processor, the load alone held 42 to 43 % of the L3 of
the host, which has two processors with 50 % each. By default `llcocc` read 4
to 6 percentage points less, and with `--disable-metric llcmr` at most 2 less.

A network load in a cgroup other than the target changes too. While intp
measured an idle cgroup, the load did 2 % fewer operations by default, and
2 % more with `--engine=stable` and the portable metrics. Each further intp
adds to that. On a 2x Xeon Silver 4514Y host with kernel 7.3.8, with the load
on any of the 64 CPUs, it did 5 % fewer operations while one intp measured an
idle cgroup, 19 % fewer with 5, 33 % fewer with 10 and 50 % fewer with 20. With
20 and `--engine=stable` it did 2 % more.

What to do about it:

- **To compare runs**, keep the engine, the metrics and the kind of target,
  and run no other profiler. The size of the change can still differ between
  two loads, or beside a neighbour on the same CPUs. Only this load was
  measured.
- **To measure the other metrics**, use `--engine=stable` with
  `--disable-metric llcmr --disable-metric membw_est`. The operations and
  the memory traffic of the load then stayed within 2 % of those without
  intp. But without eBPF some metrics, such as `nets`, are those of the
  whole host; intp names them when it starts. With the default engine and
  without `llcmr`, the load did 4 % fewer operations, because of the eBPF
  network hooks.
- **To know `llcmr` itself**, when the load has its CPUs to itself, run
  `perf stat -a -C 0-15 -e LLC-loads,LLC-load-misses` as root, with the
  numbers of these CPUs and without intp, and end it with Ctrl-C. `llcmr` is
  the second count divided by the first. Counters of whole CPUs leave this
  load as it is.

The causes:

- **The counters of `llcmr` and `membw_est`** lower the cache misses of the
  load. The likely reason is that, while they are open, the kernel does
  extra work each time that a CPU switches between tasks of different
  cgroups, to and from idle included. Without intp, this load does that
  about 43,000 times per second, on its 16 CPUs together.
- **The eBPF network hooks**, which the default engine and `--engine=ebpf`
  load, run for every packet and softirq. They raised `llcmr` by 4 points
  and `membw_est` by 10 %. The default reads closer to the load without intp
  only because this offsets a part of the first effect.
- **With the processes of the load as the target** (`-p`, `--pids`,
  `--comm`), the kernel does that work at each switch to or from one of
  their threads. `llcmr` changed less than with the cgroup: it read 4 points
  lower than without intp with `--engine=stable` and the portable metrics,
  and 1 point lower by default, which is within the uncertainty of the
  measurement. But the load was not left as it is: it switched tasks 34 to
  40 % less often.
- **A second profiler** can make the effect larger. With `--engine=stable`
  and a `perf stat` that counted on the same CPUs, `llcmr` fell to 18 %.

### Engines

`--engine` restricts every chain to one lineage, so a single intp
binary can stand in for either research variant, except for the readings
that intp has corrected and the variant has not yet
([SYNC.md](../SYNC.md)):

| Engine            | Runs                                           | Reproduces        |
| ----------------- | ---------------------------------------------- | ----------------- |
| `auto` (default)  | eBPF where it probes and keeps scope, else C   | the hybrid        |
| `stable` (`c`)    | stable-ABI backends and the shared ones        | across-intp v2.1  |
| `ebpf` (`v3.3`)   | eBPF backends and the shared ones              | across-intp v3.3  |

Under `stable` or `ebpf` a metric the lineage cannot serve reads
unavailable instead of borrowing from the other: `--engine=ebpf` gives
`mbw` and `llcocc` only through resctrl (no uncore counters, no
miss-ratio proxy), `schedlat` only from BPF, and `idle_preempt` has a
value; `--engine=stable` leaves `idle_preempt` unavailable, as v2.1
does. `--engine=ebpf` exits with status 2 when eBPF cannot load, so a
campaign never records a run of unavailable readings by accident. The
deferral rules apply to `auto` only: `--engine=ebpf` with a PID target
measures system-wide, except for the metrics whose backends both lineages
share (`mbw`, `llcmr`, `llcocc`, `membw_est`), which are still those of the
process. v3.3 is the per-cgroup variant: without a cgroup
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
  interface). A bridge has the speed of its fastest port, which is 10 Gbit/s
  with a container on it. For the whole host `netp` adds the traffic of every
  interface except `lo`, so on a container host the bytes that cross a veth
  pair, a bridge and the NIC count more than once, and so do those of a VPN.
  `--force-backend netp:procfs --iface eth0` counts one interface. Give the
  NIC, also where it is a port of a bridge: the bridge does not count what it
  passes on for a container. For a cgroup eBPF counts what
  the sockets that were made in it send and receive, but for the traffic on
  `lo`. An accepted connection belongs to the cgroup of the listening
  socket, and a socket stays in its cgroup when the process moves. `--iface`
  picks the
  interface whose speed is used, and for the whole host with the `procfs`
  and `sysfs` backends also the only one counted. These two read only the
  interfaces in the network namespace of intp: in a container that is its own
  (`scope` is `netns`), unless it runs with `--network=host`. eBPF counts those
  of all namespaces. For a target in network
  namespaces of its own, the `cgroup` backend adds the traffic of each
  namespace once, also that of processes outside the target.
  With `--target-vm` it is the traffic of the interface of that name in
  the network namespace of intp, and unavailable while there is none. The
  link speed comes from `/sys/class/net`, which `nsenter -n` leaves in the
  old namespace: give `--nic-speed-bps` there. An interface
  that appears while intp runs, or that is back after a sample without
  it, counts from its second sample on. A target whose interfaces are
  all new, as after the restart of a container, has no `netp` in the
  first one. A target with a process in the namespace of intp, or one that
  `/proc` hides, gets the host's traffic (`scope` is `system`), unless
  eBPF counts it per cgroup. When such a process joins later, `netp` is
  unavailable while it is there. Through 0.11.0 eBPF counted the traffic of
  a cgroup on `lo` too: discard those values.
- **blk** has three declared models: `svctm_busy_fraction` (canonical
  — Σ per-request service time / interval, queue-depth aware),
  `io_ticks_util` (the pure-C fallback — "device had ≥ 1 outstanding
  I/O", saturates on parallel NVMe and can read the same disk
  activity *opposite* to svctm), and `cgroup_io_throughput` (io.stat
  bytes over a fixed ceiling for the kind of disk: 3500 MB/s for NVMe,
  550 for another SSD, 180 for a hard disk, 500 when the kind is unknown,
  or `--disk-bw-max-bps`). How far `io_ticks_util` is right depends on the
  kernel ([below](#busy-time-of-a-disk-without-ebpf)). eBPF measures each
  request, but it counts one when it ends. When requests take as long as the
  interval, `blk` reads 0 while the disk is busy, and up to 100 % later. Use
  an interval of several times the longest request. Only `io_ticks_util`
  counts one disk with `--disk`; for `cgroup_io_throughput` that picks the
  ceiling. Without it, `diskstats` is the sum over all disks: two that are
  each busy half of the time read 99 %. `sysfs` always reads one disk, without
  `--disk` the first one. An NVMe disk with several paths counts once since
  Linux 6.2 and Red Hat Enterprise Linux 9.3; before that, and while its own
  `queue/iostats` is 0, the busy times of its paths are added. What is made of
  other disks (`dm-0`, `md0`) or of files and memory (`loop0`, `ram0`,
  `zram0`) does not count, and neither do optical and floppy drives (`sr0`,
  `fd0`). A network or user-space disk (`nbd0`, `rbd0`, `ublkb0`) counts, also
  when this host serves it from a disk of its own, whose I/O then counts too:
  `--disk` avoids that. The kernel counts no I/O for a disk whose
  `queue/iostats` in sysfs is 0, the default for `pmem` disks, nor for a
  partition of an NVMe disk with several paths, and none for a RAM disk
  whatever that flag is. intp then leaves the disk out and says so, and `blk`
  is unavailable when there is no other. (zram, bcache and drbd count whatever
  `queue/iostats` is, as does the device mapper before Linux 6.5.) `blk` is
  also unavailable for one sample when a disk goes away.
  `cgroup_io_throughput` counts once what a cgroup does on an LVM or LUKS
  volume or an md array, which the kernel adds to the line of that device and
  to those of the disks below it. It can be too low, by up to half, while the
  cgroup uses another partition of the same disk and also writes to a volume
  whose writes are in its own line only. Such are the volumes of dm-integrity
  with a journal, and those of LUKS on some kernels (not on Linux 7.0, nor on
  the latest updates of 6.1, 6.6, 6.12, 6.18 and 6.19). The same goes for what
  a bcache device in `writethrough` mode does not put in its cache. The root
  cgroup has no lines of its own, but the counters of the disks, so without
  eBPF its `blk` is `io_ticks_util`. `svctm_busy_fraction` leaves out loop
  devices and multipath ones (`dm-0`), whose I/O is in the requests of the
  disks below them. It has nothing of `pmem0`, `zram0` and `ram0`, whose I/O
  does not come as requests, nor of a volume on one of them. With
  `--engine=stable` the whole host counts `pmem0` once its `queue/iostats` is
  1, and `zram0` only with `--disk`. A cgroup then counts what it does on
  `pmem0` and on a volume on `zram0` or `ram0`, but not on these two
  themselves. No backend counts the files of a file system mounted with `dax`,
  which are read and written as memory. For a cgroup the kernel does not
  charge all that is written to a loop device to the disk that holds its file,
  so with both models the larger of the two counts. `blk` can then be too low,
  by up to half, while the cgroup uses another disk and also writes to a loop
  device, or reads from one whose file is in memory. It is twice as high for a
  loop device whose file is on another one, and up to twice as high without
  eBPF for what is written to one without direct I/O, the default of
  `losetup`: this counts when it is written and again when the kernel brings
  it to the disk. (Without the `io` controller nothing that the disk does for
  a loop device is charged to the cgroup, and `svctm_busy_fraction` adds up
  the two.) The first model stops at 100 % and the other two at 99 %, so none
  of them tells a full device from an overloaded one. The campaign behind this
  split is in across-intp `METRICS-ALIGNMENT.md`.
- **nets** per-cgroup exists only as the eBPF byte-share proxy
  (`softirq_byteshare_proxy`) — divergent **by design** from the
  system-wide softirq figure; parity tooling exempts it. It is that figure
  times the bytes of the cgroup over those of all network devices. A packet
  counts once for the cgroup, and at each device that it passes: three or
  four for a container behind a bridge, whose `nets` is up to four times too
  low. The bytes that a device sends include the Ethernet header, those that
  it receives and those of the cgroup do not: when a cgroup sends the smallest
  packets, `nets` is up to a third too low.
  What is dropped before it reaches a device counts for the cgroup only.
  Through 0.11.0 the devices were counted without `lo`: discard the
  values of a cgroup with loopback traffic, which were 0, or up to those of
  the whole host. Without eBPF a cgroup's `nets` is the host-wide figure, and
  the kernel counts the time of it only at its clock tick (see `/proc/stat`
  [below](#sampling-cadence-and-pid-attribution)).
- **llcocc** divides by the size of all last-level caches of the host (or
  `--llc-size-bytes`), so a load confined to one socket of a two-socket
  host reads at most 50 %.
- **llcocc** can fall while a program reads from a disk, and that is not free
  cache. What it reads through the page cache can push other data out of the L3
  of its socket without RDT counting it for anyone. On a 2x Xeon Silver 4514Y
  host, reading 1 GiB took the count of that socket from 29 to between 0 and 7
  of its 30 MiB, and a program there that had rested for 0.4 s found none of its
  16 MiB in the L3. Writes did not lower the count.
- **llcocc**'s `proxy_from_miss_ratio` fallback repeats the `llcmr`
  value of the same sample. It is directional only, never comparable to
  occupancy bytes, and never counted as RDT coverage. The samples do not
  mark it, but intp says so when it starts, and `--print-schema` has it as
  the `backend`. Through 0.10.0 it read the
  `llcmr` counters a second time and measured only the microseconds since
  `llcmr` had read them, so discard proxy values from earlier releases
  (ADR-0019).
- **llcmr** reports its counter family as `event_family` in
  `--print-schema`: `ll_read` (LLC-loads / LLC-load-misses, the
  canonical host reading), `arch_cache_refs` — the architectural
  cache-references/misses a KVM guest falls back to when its vPMU refuses
  the LL-read events, and what AMD hosts have (see
  [below](#cross-vendor-portability)) — or `vendor_raw`, the raw codes of
  the same two events of Intel. Readings on the last two rank workloads but
  are not comparable with a host `llcmr` value.
- **mbw** is a share of a detected ceiling: the populated memory
  channels of every socket x configured MT/s x 8 B. The channels come
  from EDAC, else from the DIMMs dmidecode lists, but no more than the
  sockets have, else all that they have. How many a socket has is the number
  of its uncore_imc boxes or, on AMD from Zen to Zen 3, follows from the name
  of the processor. The numerator covers every socket too, but for one whose
  CPUs are all offline: on Intel and AMD the kernel then does not count the
  traffic of its memory controllers. `--print-schema` shows the ceiling in
  bytes per second (`ceiling_bps`), where it is from (`ceiling_source`) and
  whether it is a guess (`ceiling_fallback`). When dmidecode is not
  installed, cannot run (no root) or reports no speed, the speed defaults
  to DDR4 2400 MT/s, which can understate a DDR5 host several times;
  `ceiling_fallback` is then `true`. So it is without EDAC where intp does not
  know how many channels a socket has: two DIMMs can share one, and `mbw` then
  reads half. Where the names of the DIMMs in dmidecode show that some share a
  channel (two of `P0 CHANNEL A`), intp goes by those names, unless they show as
  many channels as the sockets have. `ceiling_fallback` is then `true` too, since
  the names are those of the firmware. When there are no more DIMMs than
  channels, two share one and the names do not tell, `mbw` reads half without a
  mark. Pass `--mem-bw-max-bps` for absolute claims.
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

The samples have no place for such limits. When it starts to sample or to
serve, intp therefore says on stderr which values have them, and
`--print-schema` says it in `caveats`. These are the values that

- go by a guess: 100 % of `netp`, of `mbw`, or of the `blk` of a cgroup
  without eBPF, and `nets` from `procfs_throughput`, which takes 1 µs for
  each packet, or of a cgroup, by its bytes;
- are of more than the target: of the whole host, or `netp` of all processes
  in the network namespace of the target; or of all disks or interfaces,
  although `--disk` or `--iface` names one; or everything of the whole host,
  since the target is the root of all cgroups, as when `podman inspect` gives
  no path for a container that does not run;
- count the same traffic more than once: `netp` of the whole host, where
  packets pass through several interfaces, as those of a container do;
- are of less: `netp` and `nets` of the sockets that were made in the
  cgroup, `netp` without eBPF of the network of a container that intp runs in,
  `blk` with eBPF without what the kernel writes back later, for a
  cgroup without the `io` controller, `blk` with eBPF without the `pmem` disks
  of the host, and `blk` from `sysfs` of one disk only, although no `--disk` is
  given;
- are not what the metric stands for: `llcmr` from other events than those
  for the last-level cache, `llcocc` that repeats it, and `schedlat` from
  PSI, the share of the time in which a task waited;
- can be too low because the counters change the load: `llcmr` and `membw_est`
  of a cgroup or of processes ([above](#effect-on-the-load));
- the kernel does not measure, or not in time: `nets` and `blk` that go by its
  clock tick, and `cpu` of the whole host when it was started with `nohz=off`;
  `blk` without eBPF, on each kernel for its own reasons
  ([below](#busy-time-of-a-disk-without-ebpf)); `cpu` of a process or a cgroup
  on CPUs with `nohz_full`; `cpu` from BPF programs before Linux 5.16, which is
  without real-time tasks; and `schedlat` per thread from Linux 6.12 on, which
  has some of the time that they slept.

Units: the C API/JSONL/Prometheus carry ratios [0,1]; `tsv-legacy-v1`
renders integer percent (the frozen IADA contract). Canonical formula
derivations live in across-intp `docs/METRICS-DEEP-DIVE.md` at the
pinned commit (see [SYNC.md](../SYNC.md)).

### Busy time of a disk without eBPF

`io_ticks_util` is the time for which a disk had requests, as the kernel
counts it: in whole clock ticks, of 1 to 10 ms. When a sample is shorter than
that, the next ones get the rest. The versions of the kernel count
differently. intp corrects them as far as the other counters of the disk tell:
how many requests ended, how long these took, and how many are left.

- **Linux 6.10 and later**, earlier ones with the stable updates of mid-2024
  (6.1.93, 6.6.33, 6.8.12, 6.9.3) and Red Hat Enterprise Linux from 9.5 and
  from 4.18.0-553.22 on count the ticks that begin while a request is at the
  disk. On average that is right, but not for short requests that keep step
  with the tick: a disk that is busy for a fifth of the time can read 0, and
  another one several times too much.
  Of a disk with partitions they leave out the time until a request starts
  while others are at one of them: a disk that was busy for 94 % of the time
  read 50 %. So `blk` is at least that of each partition, and too low while
  several of these are in use at a time.
  When several requests start at the same moment on a disk or a partition
  that had none, the time before them can count as busy. From Linux 6.10 on,
  and with those kernels of Red Hat, intp then goes by the time that the
  requests took, if none is left at the end of the sample, and a sample is
  without a value when more has counted than it lasts. `blk` can still be too
  high: a disk that was busy for 17 % of the time, with 16 requests at a time,
  read 24 to 46 % on average, and up to 87 %. That of a disk with partitions
  can also be too low then.
  The earlier ones do not show every request, so there intp takes their count
  as it is: a disk that was busy for 3 % of the time read 11 % on average, and
  up to 99 %. Such a request is one for which the disk first writes its cache,
  as for `fsync`: a sample within that reads 0, and the time comes in the one
  in which it ends. Use an interval of several times the longest one.
- **Linux 5.0 to 5.17** and the earlier kernels of Red Hat Enterprise Linux 8
  and 9 count every tick in which a request starts, and most of them the rest
  of its time when it ends. There intp goes by the time that the requests took
  when that is less, and a disk that has the same request at the start and at
  the end of a sample was busy for all of it. So `blk` is too high for short
  requests of which several are at the disk at a time, and up to 99 % in the
  sample in which a long one ends. It can be too low for long ones when the
  next one starts before the last one has ended, or at that moment: a disk that
  was always busy with requests of 40 ms, one every 30 ms, read 47 %, and one
  that was busy for 59 % of the time, with requests of 500 ms and short ones
  beside them, read 21 %. When requests take as long as the interval, a sample
  in which one starts or ends can read next to nothing. Before 5.7, and with
  Red Hat Enterprise Linux before 8.3, but not with the updates of 5.4, `blk`
  can be too low for all that take more than two ticks.
- **Linux 5.18 to 6.9 without those updates** counts like that too, but its
  version does not tell, and intp takes its count as it is. `blk` can be far
  too high for short requests, and too low for long ones that overlap.
- **Linux before 5.0** is right for a disk without blk-mq. With it, Linux 4.14
  to 4.16 counts next to nothing of a request that is alone at the disk, and
  too little while there are few. Linux 4.17 to 4.20 counts for a disk without
  an I/O scheduler the time before each request of a partition too. There intp
  takes the disk for no busier than its partitions and its own requests
  together.

The time of the requests of a volume or an array (`--disk dm-0`, `md0`), of
bcache, drbd, zram and pmem, and of an NVMe disk with several paths from Linux
6.2 and Red Hat Enterprise Linux 9.3 on, is in whole ticks too. On Linux 5.0 to
5.17 a busy one can read 0, and on later kernels intp does not go by that time.
Some volumes hold a request back before the kernel shows it, as dm-thin does
while it allocates, and dm-delay. From Linux 6.10 on, and with those kernels of
Red Hat, samples of such a volume can then be without a value while it is busy.
The mean of the others is too low, most of all with a short interval.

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
| `llcmr` | from the `arch_cache_refs` family, directional only |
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

| Vendor             | `mbw`, whole host                                    | `mbw`, process or cgroup | `llcocc`                                 |
| ------------------ | ---------------------------------------------------- | ------------------------ | ---------------------------------------- |
| Intel (Skylake+)   | uncore IMC `cas_count_read/write`                    | resctrl MBM              | resctrl `llc_occupancy` (CMT)            |
| AMD, Zen to Zen 3  | `amd_df` PMU, DRAM data beats of every channel       | resctrl MBM              | resctrl `llc_occupancy` (AMD L3 monitor) |
| AMD, Zen 4 onwards | resctrl MBM                                          | resctrl MBM              | resctrl `llc_occupancy` (AMD L3 monitor) |
| ARM Neoverse       | `arm_cmn` PMU, requests of the home nodes to memory  | MPAM through resctrl     | MPAM through resctrl                     |

The whole host falls back to resctrl too when the uncore PMU cannot be
used. Without either source `mbw` is reported as unavailable, not as
zero, and `llcocc` repeats `llcmr` (see above). Through 0.11.0 the `mbw`
of the whole host was that of one memory channel on AMD, from Zen 4 on that
of an event with another meaning, and always 0 on ARM, even with resctrl at
hand: discard those values.

`llcmr` uses the kernel's events for the last-level cache (read accesses
and read misses) and, where they do not open, its generic
cache-references and cache-misses, or raw codes on Intel. There all of
these count the last-level cache. On ARM the generic ones count
the L1 data cache, and on AMD a core counts nothing beyond the L2. So on AMD,
and on ARM where only the generic ones open, intp says when it starts that
`llcmr` is not of the last level, `event_family` is `arch_cache_refs`, and
`membw_est`, which needs the misses of the last level, is unavailable.

The AMD and ARM backends follow the sources of Linux and have not been
tried on such a host yet.

`src/core/detect.c` probes the hardware when intp starts, and
`intp --list-backends` prints what it found.

The full hardware compatibility matrix is in
[`across-intp/docs/HARDWARE-COMPATIBILITY.md`](https://github.com/GGRV-PUCRS/across-intp/blob/main/docs/HARDWARE-COMPATIBILITY.md).

---

## Sampling cadence and PID attribution

- Default sampling interval: **1 s** (matches the original IntP paper).
  `--interval` changes it. intp accepts intervals from 1 ms, but those
  below 100 ms have not been validated.
- **What a sample covers:** the time since the metric was last read. This
  is one interval, or more after samples in which the metric could not be
  read, or when intp itself was held up (stopped, or without a CPU to run
  on): the value is then the mean over all of that time. Only `llcocc` is
  what the cache holds at the time of the sample. The samples that intp
  could not take in time are left out, so the timestamps have a gap.
  When a counter has started over, the metric is unavailable for one sample.
- **System-wide** mode: `intp` (no target). Aggregates across all
  PIDs; uses `/proc/stat`, system-wide `perf_event_open`, and what
  resctrl counts in all control groups together.
- **Per-PID** mode: `intp -p <pid>`, `--pids a,b,c` or `--comm name`.
  Uses `/proc/<pid>/stat`, `perf_event_open` on each thread, and a
  resctrl `mon_group` for the target. `cpu`, `llcmr`, `mbw`/`llcocc`
  (resctrl) and `netp` (when the process has its own network namespace)
  are per-PID; `nets`, `blk` and the portable `psi_mem`, `psi_io` and
  `steal` have no per-PID source and are host-wide, as intp says when it
  starts. The BPF programs attribute per cgroup or host-wide only, so
  under `--engine=auto` the eBPF `cpu` and `netp` backends step
  aside for the per-PID ones. `llcmr` and the portable `membw_est`,
  `schedlat` and `psp` read every thread of the target
  (`/proc/<pid>/task`), not only the process leader. The last two have no
  value from there while the target has 16384 threads or more, nor for a
  sample in which one of its threads ended, joined or left: `/proc` keeps
  nothing of what that one did last. Through 0.11.0 both were too low then.
  At an interval of 1 s they read about a quarter of the right value where
  threads live for 0.5 s, and a tenth to less than a hundredth of it where
  they live for 5 ms. For a cgroup the BPF programs count them all. intp finds
  a thread that started and ended between two samples by the CPU time of the
  target. It misses one that ran for less time than the target uses while intp
  reads its busy threads, about 20 µs for each (or all its threads, when more
  than 64 and a quarter of them are busy). Where idle threads wake up all the
  time that is up to three times what they use while intp reads all threads,
  but never more than a twentieth of what the target used in the sample. At a
  short interval (below 100 ms, or below 1 s with thousands of threads) it can
  leave out a sample for nothing while other programs start threads. The
  kernel adds a wait to the counter when it is over, so with waits that are
  longer than the interval `schedlat` reads 0 and then too high. From Linux
  6.12 on the kernel also counts the sleep of a thread as a wait when it moves
  the thread to another CPU right after it went to sleep. `schedlat` of a
  process, and of a cgroup without eBPF, can then be far too high where
  threads sleep and wake up. On 6.12 most samples of such loads were 1.5 to 4
  times too high, and some read 100 % for 2 %. On 7.0 and 7.3 it was less:
  next to busy threads 4 to 7 % for 3 %, and single samples several times too
  high. Through 0.10.2 `llcmr` and `membw_est` counted the leader and what it
  created after intp started, so a process whose worker threads were already
  running could read 0. The processes are those that exist when intp starts,
  also with `--comm`. `cpu` has no value for the sample in which one of them
  ends, and intp says when all have ended: a service that restarts needs `-c`.
  From the next sample on only the metrics of the whole host have a value, also
  when something that the processes started still runs, which `-c` measures.
  Through 0.12.0 `cpu` went on with 0, and those that come from counters with
  what the processes had started, or with 0.
  Another program that gets the ID of one that has ended is not measured,
  unless it gets it within the same interval.
  Up to then the two counters and the resctrl group also follow the
  threads and processes that the target creates later. When a thread starts
  while the counters open, intp opens them again. After eight times, which
  takes a program that starts threads all the time, it goes on with a message
  that some threads may be missing. Child processes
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
  session of `sshd`, does not count. One exception is `netp` and `nets`
  with eBPF, which go by the cgroup in which a socket was made: that of the
  service for a connection that `sshd` has accepted. The other one is
  `llcmr` and `membw_est` without root or `CAP_PERFMON` at
  `perf_event_paranoid` 1. They follow the
  threads that are in the cgroup and what those start, wherever it goes, and
  see what enters from outside only when all of those have ended. The
  portable `schedlat` and `psp` re-read `cgroup.threads` over the subtree
  every interval, so threads created after start are counted. Where that
  lists a thread of another PID namespace, which has no ID for `intp`,
  `psp` and the counters per thread are unavailable. So is `schedlat`, or
  it comes from the PSI of the cgroup when such a thread is there at the
  start. A cgroup that
  is removed and created again under the same path, as when a service restarts,
  goes on being measured. What is read per cgroup is unavailable while it is
  gone, which intp says the first time, and in the first sample after that. The
  CPU time and the I/O of the root cgroup are those of the host, so `cpu` reads
  as without a target. Without eBPF so does `blk`, `schedlat` comes from PSI,
  and `psp` is unavailable.
  A cgroup v1 directory is measured
  without eBPF, which knows the cgroups of v2 only. Without the `cpuacct`
  controller its `cpu` and `psp` are unavailable, and `schedlat` is that of
  the host. It has no pressure files either, so its `psi_mem`
  and `psi_io` are those of the host, as `--print-schema` shows with the
  backends `psi_mem_system` and `psi_io_system`.
- **Attach order and `llcocc`:** for a PID or cgroup target, the L3
  charges a line to the monitoring group that brought it in, and a later
  hit does not move the charge (kernel documentation of resctrl, "Notes
  on cache occupancy monitoring and control"). Data that was already in
  the L3 when intp started is therefore not counted until it is replaced.
  How much is missing depends on the load. On a 2x Xeon Silver 4514Y
  host, a stress-ng load that only reads 20 MB in the L3 showed `llcocc`
  24 to 30 % with intp started first and 1 to 8 % with intp started after
  it; one that reads and writes 16 MB showed 29 % and 24 %. A load that misses
  the cache replaces its lines and is counted within the first sample. The
  network load of "Effect on the load" missed little on 32 CPUs, and
  `llcocc` took 1 to 8 s to settle.
  To measure one that lives in the cache, start intp first and then the
  load, from a process that is already in the cgroup (a container's
  shell, for example): what it forks inherits the monitoring group. An
  empty cgroup is not enough. intp enrols a task that enters from
  outside at its next sample, after the task has filled the cache.
- **Sharing the PMU:** on that host a CPU can count four of the events
  behind `llcmr` and `membw_est` at once, and intp uses three. When
  `perf` or another profiler counts the same events on the target, the
  kernel makes them take turns. intp scales each count by the time that
  the counter had its turn, as `perf stat` does, also for the memory
  controllers behind `mbw`. A sample in which no counter had a turn has no
  value. For the `membw_est` of a cgroup, a clock on each CPU says how long the
  cgroup ran there. 0.12.0 took this from the counters, whose time the kernel
  can go on with after the cgroup has left the CPU. `membw_est` was then too
  high: by a sixth in many samples of a load with six threads, and 3 to 19
  times as high in others, most of all while another profiler counted the
  cgroup too. For the children that end while they wait for a turn,
  each of the two metrics has another file descriptor for each thread. When
  the target has more threads than an eighth of the limit (`ulimit -n`) intp
  does without them, and says that the two metrics can be too low.
- **CPUs that go offline:** the kernel then ends the counters of that CPU,
  and a suspend does it to all CPUs but one. intp opens them again when a
  CPU goes or comes and after a suspend, so `llcmr`, `membw_est` and the
  `mbw` of the memory controllers have no value in one sample. For a cgroup
  it does not notice a CPU that was offline for less than an interval. When
  such a CPU read the memory controllers, `mbw` of the whole host can miss
  what the memory of its socket moved for some 10 ms, until another CPU took
  over. Through 0.11.0 these metrics left out a CPU that had been offline to
  the end of the run. In 0.12.0 `llcmr` and `membw_est` of the whole host had
  no value while a load on some CPU slept and woke up very often and any
  program counted a cgroup, as another `intp` with `-c` does. `mbw` could have
  none when that CPU was one of those that read the memory controllers. It
  still can on Linux 6.2 to 6.6.1 and Red Hat Enterprise Linux 9.3 and 9.4,
  where the kernel stops these counters too, and not only their times.
  `cpu`, `steal` and `schedlat` (not from PSI) are shares of the CPUs that
  are online, and have no value in the sample in which their number changes.
  `cpu` of the whole host also has none in one in which a CPU went offline and
  came back.
  Through 0.11.0 `schedlat`, and `cpu` of a cgroup or from BPF programs, took
  the number at the start, and so did `nets` without eBPF.
- **`/proc/stat`:** the kernel measures the idle time and `steal`, but counts
  most other fields only at its clock tick, whoever is running then. So `cpu`
  of the whole host is the time that was not idle. Through 0.11.0 it went by
  all fields, whose sum is not the time that has passed, and so did `cpu` of a
  process, `steal` and `nets` without eBPF: a host that was 11 % busy with
  short tasks read 0 to 45 %, and a process 41 % busy read 33 to 69 %.
  Discard `cpu` of such loads. When Linux was started with `nohz=off`, the
  idle time goes by the tick as well, and `cpu` of the whole host is still
  wrong for short tasks unless it comes from eBPF (`--engine=ebpf`). So it is
  in a kernel that was built without `CONFIG_NO_HZ_COMMON`, which intp cannot
  see. The time in softirqs, from which `nets` without eBPF is made, is one of
  the fields that go by the tick, unless the kernel has
  `CONFIG_IRQ_TIME_ACCOUNTING` (which intp cannot see either): for short
  bursts of packets that keep step with it `nets` reads 0, or many times too
  much.
- **CPU time and the clock tick:** the kernel brings the time of a task that
  goes on running up to date only at its clock tick. What it adds then can be
  more than a short sample has. `cpu` keeps the rest for the next one. Through
  0.11.0 a process that was busy on each of 4 CPUs read 14 to 20 % at an
  interval of 1 ms. `/proc` also shows CPU time in steps of 10 ms, so at such
  intervals only the mean of many samples is right: one busy thread on 4 CPUs
  reads 0, 50, 0, 50 % at 5 ms. At 100 ms, `cpu` of the whole host or of a
  process still goes in steps of 10 percentage points with one CPU, and of 2.5
  with four. On CPUs with `nohz_full` that tick comes about once a second
  while a single task runs, so `cpu` of a process or a cgroup there needs an
  interval of several seconds. That of the whole host does not.
- **`cpu` as a share of a quota:** with `--cpu-norm=cgroup` and a limit in
  `cpu.max`, use an interval that is a multiple of the period of the limit,
  which is 100 ms by default. A cgroup can use up its quota at the start of
  the period. A sample with two such starts then goes past 100 %, where `cpu`
  stops, and the next one has one: one that was always at its limit read 92 %
  on average at 250 ms, and 87 % at 150 ms.
- **Cache counts of older releases:** through 0.11.0 the eBPF backends
  `ebpf_perf` of `llcmr` and `ebpf_llc_misses` of `membw_est` did not count
  every event. On each CPU they stopped at 1000 times
  `kernel.perf_event_max_sample_rate` events per second, a limit that the
  kernel lowers by itself. Under a load that misses the L2 cache often,
  `llcmr` then went to 100 % and `membw_est` stayed at the limit. `llcmr`
  used that backend by default, except for a process or inside a VM, and
  `membw_est` with `--engine=ebpf`. Discard those values where a CPU may
  have reached the limit
  ([ADR-0021](design/0021-count-llc-events.md)).

The per-PID resctrl plumbing is the trickiest part because resctrl
groups are mutually exclusive — a task can be in exactly one
`mon_group` at a time. `intp` creates its own `mon_group` for the
target and puts the target's tasks in it at the start (for a process,
those of its descendants too). At every sample it adds those that are missing,
and for a cgroup it gives back those that left. It tears the group
down on exit, and reaps groups left behind by a crashed run. The group is named
`intp_v2_rdt_<PID>_ns<PID namespace>`, and `intp` holds a lock on its directory:
one that nobody has locked was left behind. `/sys/fs/resctrl` cannot be
unmounted meanwhile. Through 0.11.0 only the PID in the name told that, so an
`intp` in a container removed the groups of the others. One of this version
that measures a process or a cgroup in a container still removes those of the
older versions outside.

`intp` mounts `/sys/fs/resctrl` when nobody has, which needs root, and leaves
it mounted. For a service, `packaging/systemd/sys-fs-resctrl.mount` does it. The
kernel mounts it only once. When it was unmounted, but a service that had
started before still has it in a mount namespace of its own, mounting it fails
(`mount` says "already mounted or mount point busy"). `intp` goes on without
it: `mbw` of a target is unavailable, on AMD from Zen 4 on that of the whole
host too, and `llcocc` repeats `llcmr`.
`grep -l /sys/fs/resctrl /proc/[0-9]*/mountinfo` finds the processes, and
`nsenter -t PID -m umount /sys/fs/resctrl` in each such namespace frees it.

`mbw` and `llcocc` have no value for a sample in which a thread has entered the
cgroup from outside, or has left it: what it did until then is missing in the
counts, or is in them although it should not be. Through 0.11.0 `mbw` was too
low or too high in such a sample. What a process of the cgroup starts is in the
`mon_group` from its birth, and costs no sample. A process that enters the
cgroup and ends before the next sample is not seen, and what it moved is
missing. When one leaves it and ends before the next sample, all that it moved
is counted. Where threads start and end within microseconds all the time
(`stress-ng --vfork`), `intp` cannot always see whether the `mon_group` has all
of them. It looks ten times, and if it still does not know, `mbw` and `llcocc`
have no value, and a message on standard error says why.

What a thread was about to start when `intp` put it into the `mon_group` is not
in there. `intp` finds it at the next sample, which then has no `mbw` and no
`llcocc`. Through 0.11.0 it stayed out for a process target. There `intp` goes
by the parents: a process that has lost its parent is found only if it is in
the `mon_group`, or if `intp` has seen it before. It looks at every thread of
the target at each sample, which takes about 25 µs for each of them, so 0.1 s
for 4000 (on a 2x Xeon Silver 4514Y host). At a short interval `intp` then
takes fewer samples.

When something else takes a thread of the target out of the group during the
run, such as `pqos` that limits the cache of a process, `intp` puts it into a
group of its own again, and `mbw` and `llcocc` have no value for that sample.
Through 0.11.0 a thread of a process target stayed out, and what it did was
missing in both from then on, without a message.

Only one `intp` at a time can measure a thread through resctrl. While another
one measures any thread of the target, `intp` leaves all of them where they are
and says so on standard error: `mbw` and `llcocc` have no value until that one
has ended, and then again. An `intp` for the whole host is in nobody's way.
Through 0.11.0 the second one took the threads of the first, without a message:
for a process, `mbw` of the first was then about 0, and for a cgroup each of the
two had a part of it. `llcocc` was too low. One of these versions still does so
to a newer `intp`, which has no value for the two metrics until the other one
has ended.

`mbw` and `llcocc` have no value while the kernel refuses a thread of the
target, nor for the first sample after that, where what the thread did is
missing. When it refuses one at the start, the two do not use resctrl in that
run, unless that ends by itself: the thread has just got another control group,
or another program or the kernel is busy with the groups. Then `intp` waits.
The message on standard error says which.

On some CPUs (AMD) the kernel has no count for an L3 cache where the target
does not run, or has not for a while. Such a cache adds nothing. `mbw` has no
value for the sample in which a cache gets its first count, loses it, or has
one again, since what was counted is not that of the whole time. When no cache
has a count, neither metric has a value. When the kernel has no counter left
for the target (`Unassigned` in its files), `mbw` has none until it gets one,
and when that is so at the start, `mbw` has none in that run.

The kernel lets a thread only into the monitoring groups of its own control
group. When threads of the target are in other control groups than the
default one, because their cache or memory bandwidth is limited, `intp` makes
one `mon_group` in each of these and adds up what they count. Each takes one
RMID. A thread that leaves the cgroup goes back to its control group and
keeps its limits. Through 0.11.0 `mbw` was unavailable for such a target, and
`llcocc` was the `llcmr` proxy.

For the whole host `intp` adds up all the control groups. Through 0.11.0 it
read the default one only, so `llcocc`, and `mbw` where it comes from
`resctrl_mbm`, left out what ran in the others.

The kernel adds the monitoring groups of a control group to its count, but
leaves out what has no counter at that moment, and does not say so (some CPUs
have fewer counters than groups). So `intp` looks at each group, also at those
of other programs. `mbw` has no value while one of them is `Unassigned`, nor for
a sample in which one is made or removed, or gets or loses its counter. Two
things can still be missing: what a group did that was made and removed between
two samples, and what one did that was `Unavailable` at both of them, as when
an AMD CPU gave its counter to another group.

Some AMD hosts do not assign the counters: those before Zen 5, and those whose
groups have no file `mbm_L3_assignments`. There nothing tells whether the
threads of a control group outside its monitoring groups have a counter, so
`mbw` of the whole host has no value while a control group other than the
default one has monitoring groups. When `mbw` cannot be read from resctrl at the
start, for this reason or one of the above, it does not use resctrl in that run.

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
