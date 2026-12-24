# ADR-0021 — Count the cache events, do not sample them

- **Status:** Accepted; implemented for 0.12.0
- **Date:** 2026-12-23
- **Deciders:** Lead maintainer
- **Amends:** [ADR-0006](0006-cgroup-and-vm-attribution.md) (the eBPF `llcmr`), [ADR-0013](0013-engines-and-resync-v0.2.1.md) (`ebpf_llc_misses` in §4, `llcmr` in §5), [ADR-0019](0019-guest-llc-readings.md) (its decisions 2 and 3 for `ebpf_perf`, and the sampling periods that it kept)
- **Related:** [ADR-0003](0003-ebpf-acceleration.md), [SYNC.md](../../SYNC.md)

## Context

across-intp v3.3 reads the LLC references and misses with two
`perf_event` BPF programs on each CPU, and intp ported them in 0.9.0 as
`llcmr:ebpf_perf` and `membw_est:ebpf_llc_misses`. Each event raises an
interrupt when it has counted 1000 times, and the program adds 1000 to a
map.

The kernel limits those interrupts. An event that has used up its share of
`kernel.perf_event_max_sample_rate` in a timer tick stops until the next
one, and what happens meanwhile is not counted. The limit is 100000 per
second at boot, for each event on each CPU, and the kernel lowers it by
itself when the interrupts take long. Nothing in the BPF program or in the
map tells that it happened.

With a limit of 20000, a CPU counts at most 20 million references per
second, and as many misses. A load that does not fit in its L2 cache makes
several times more. Then both counts stop at the same limit, and the ratio
goes to 100 % whatever the load does. On a 2x Xeon Silver 4514Y host
(kernel 7.3.8), with four threads that each read a buffer of their own:

| Load | `perf stat` | `cgroup` | `ebpf_perf` |
| --- | --- | --- | --- |
| random reads in 5 MB | 0.8 % | 0.8 % | 5.5 % |
| random reads in 10 MB | 25.8 % | 25.8 % | 100 % |
| random reads in 64 MB | 88.2 % | 88.2 % | 100 % |
| sequential reads in 256 MB | 99.2 % | 99.0 % | 100 % |

`membw_est` with `--engine=ebpf` read 5.1 GB/s for each of the last three,
which is the limit of four CPUs. Counted in full, they read 6.2, 17.2 and
28.2 GB/s. The interrupts also took 3 to 5 % of the speed of these loads.

`--engine=auto` read `ebpf_perf` for the whole system and for a cgroup on
bare metal. ADR-0019 had found the other end of the same mechanism, a low
rate of events that reads 0 for seconds, and left it to the counting
backends inside a VM only.

## Decision

1. **The cache events are counted.** A counting event raises no interrupt
   and has no such limit. For a cgroup the kernel switches it with the
   tasks (`PERF_FLAG_PID_CGROUP`), so no program is needed.
2. **Both engines use the same backends for it.** `cgroup` and
   `perf_hwcache` of `llcmr`, and `membw_cgroup` and `perf_hwcache` of
   `membw_est`, belong to both lineages, as those of resctrl do.
3. **`ebpf_perf` and `ebpf_llc_misses` are gone**, with their two BPF
   programs and the fields of the map that they filled. intp says so when
   `--force-backend` or `--disable-backend` names one of them, and goes on
   without the option.

## Alternatives

- *A longer period.* It moves the limit and keeps it, and a low rate then
  reads 0 for longer.
- *Reading counting events from a BPF program at every switch of tasks.*
  The kernel does that already for a cgroup.

## Consequences

- **Discard `llcmr` of `ebpf_perf` and `membw_est` of `ebpf_llc_misses`**
  from every release through 0.11.0, unless no CPU made more events per
  second than 1000 times the limit. `backend` in `--print-schema` tells
  which one was used. The readings of `--engine=stable`, of a process under
  `--engine=auto` and of a guest under `--engine=auto` did not sample.
- With a process target, `--engine=ebpf` gives `llcmr` and `membw_est` of
  the process. It gave those of the whole host.
- With `--portable-metrics`, `--engine=ebpf` uses three PMU counters on a
  CPU instead of two, as `--engine=stable` does.
- The counters of a cgroup can change the load. While they are open, the
  kernel does extra work each time that a CPU switches between tasks of
  different cgroups, to and from idle included (`perf_cgroup_switch()`). On
  the host above and without intp, `stress-ng --sock 16` on 16 CPUs switches
  tasks about half a million times per second, and about 43,000 of these
  change the cgroup. Counters for the whole of each CPU leave this load as
  it is, and show its `llcmr`.

  The table compares each case with the load without counters of a cgroup,
  in the same set of runs. A set has 3 runs of each case. Where a case was
  in more than one set, the numbers are the smallest and the largest result
  of a set. Set C ran in Docker, the others on bare metal. The code changed
  on the way to 0.12.0: sets A to C ran one version, sets D to G a later
  one, and sets H and I both this one and one that is later still, which
  count as separate results here. Set F compared the first two versions, and
  sets H and I the last two. They gave the same results within the
  uncertainty. Within a set, the operations are uncertain by up to 2 points
  and the traffic by up to 10 (95 %). The load alone did 15,000 to 15,700
  operations per second, depending on the set, for a reason that was not
  found. So compare two cases only where they share a set. The last column
  says by how many percentage points `llcmr` was lower than that of the load
  alone in the same set.

  | Case | Sets | Operations | Memory traffic | `llcmr` | Points lower |
  | --- | --- | --- | --- | --- | --- |
  | the load alone | all | – | – | 30 to 33 % | – |
  | intp by default | A C D F H I | −2 to 0 % | −10 to −7 % | 27 to 30 % | 3 to 5 |
  | intp by default without `llcmr` | E | −4 % | +2 % | – | – |
  | `--engine=stable`, portable metrics | A C D H I | +4 to +5 % | −13 to −9 % | 23 to 25 % | 6 to 8 |
  | the same without `llcmr` and `membw_est` | B C | +1 % | +1 to +2 % | – | – |
  | `--engine=ebpf`, portable metrics | B C D | −1 to +1 % | −11 to −8 % | 26 to 28 % | 4 to 5 |
  | the same without the network hooks, in a test build | B C | +5 % | −14 to −12 % | 22 to 24 % | 8 to 9 |
  | intp by default, with the processes of the load as the target | D G | −3 to −2 % | −4 to −2 % | 29 % | 1 |
  | `--engine=stable`, portable metrics, with the processes as the target | D G | +1 % | −5 to −4 % | 25 to 26 % | 4 |
  | intp by default, on another cgroup that does nothing | E | −2 % | −2 % | – | – |
  | `--engine=stable`, portable metrics, on another cgroup | E | +2 % | −4 % | – | – |
  | the counters of `llcmr` and `membw_est` in `perf stat`, without intp | A B | +6 % | −12 to −10 % | 24 % | 8 |
  | the same counters of another cgroup, without tasks | A | +4 % | −7 % | – | – |
  | the same counters, and a second `perf stat` on the CPUs of the load | B | +10 % | −21 % | 18 % | 14 |

  The operations are those of the whole run. The traffic from and to memory,
  as resctrl counted it, and `llcmr`, as intp or `perf stat` showed it, are
  from 15 to 45 s after the load started. With all sets of a row taken
  together, the traffic fell by 8 % with intp by default (95 %: 6 to 9 %),
  and by 12 % with `--engine=stable` and the portable metrics (10 to 13 %).

  The counters of another cgroup change the load although they count
  nothing. So a good part of the effect does not come from the counting. The
  likely cause is what the kernel does at each change of cgroup while a CPU
  has counters of any cgroup: it stops all counters of the CPU and starts
  them again (read in the source of Linux 6.12). The load then runs
  differently. In the runs with the counters of its own cgroup and a second
  `perf stat`, only 9,000 to 14,000 switches per second changed the cgroup.
  So the CPUs went idle less often. In these runs the load also did more
  operations.

  The counters of a process are those of its threads. The kernel takes them
  out and puts them back at each switch to or from one of these threads
  (read in the source of Linux 6.8). Here too it is the load that changes:
  counters of whole CPUs that ran beside intp counted 7 to 10 % fewer misses
  than in the runs of the load alone.

  The second `perf stat` counted five hardware events for the whole of each
  CPU. Such counters change nothing alone, but they make the effect of those
  of the cgroup larger. In earlier runs that all had that `perf stat`, 12
  with `--engine=stable` and 12 without intp, the load made 31 % fewer
  `LLC-load-misses` with intp, and `llcmr` read 18 %. v3.3 of across-intp
  samples its events in the same cgroup, and in 6 runs with such a
  `perf stat` the misses fell by only 2 %, which is within the uncertainty.
  The cause above does not explain that.

  With `--engine=stable` in Docker, `mbw` read 13 % lower with the counters
  than without them (9 to 17 %). The eBPF network hooks raised `membw_est`
  by 10 % (8 to 12 %). They lowered the operations by 4 to 5 %, about as
  much as the counters raise them.

  `llcocc` was measured later, with intp 0.12.0, stress-ng 0.17.06 and Linux
  7.3.8. The load ran differently than in the sets above, for a reason that
  was not found: alone on the same 16 CPUs it did 16,800 to 17,100 operations
  per second, and `llcmr` read 11 to 16 % with intp by default. So do not
  compare the next table with the one above.

  The table gives what the load held of the L3 of the two sockets together,
  so one full socket is 50 %. It is the occupancy that resctrl counted for the
  monitoring group of the load, read twice per second. intp makes that group;
  without intp, the test made one. Each case has its lowest and highest run,
  with the number of runs in brackets.

  | Case | 16 CPUs | 32 CPUs, group first | 32 CPUs, load first | 32 CPUs, group after group |
  | --- | --- | --- | --- | --- |
  | the load alone | 41 to 43 % (7) | 43 % (2) | 41 to 42 % (3) | 41 to 42 % (5) |
  | intp by default | 41 to 43 % (7) | 39 to 40 % (2) | 34 to 39 % (3) | 35 to 37 % (5) |
  | intp by default without `llcmr` | 41 to 43 % (4) | – | 41 to 42 % (3) | 40 % (2) |
  | `--engine=stable`, portable metrics | 40 to 44 % (3) | – | – | – |

  In the first three columns a run is a load of 22 s, and its value is the
  mean from 9 s on. The group was there before the load, or it was made 4 s
  after the load had started; on 16 CPUs both orders gave the same. In the
  last column the load kept running while one group followed the other, for
  14 s each, and the value is the mean of the last 5 s.

  On all 32 CPUs of the socket, the load held 4, 5 and 6 points less with intp
  by default than alone, by the means of the three columns. Without `llcmr` it
  was at most 2 points less, so its counters are the likely cause. A group
  that was made while the load ran took 1 to 8 s to come within 2 points of
  its later occupancy (METRICS, "Attach order and `llcocc`"). `llcocc` comes
  from the same count, and its mean was within 1.3 points of the table's
  in every run of 22 s with intp.

  In the runs with a separate `perf stat`, `membw_est` was within 1 % of
  what that one counted, also with processes as the target. So intp reads
  correctly what the CPUs did.
- v3, v3.2 and v3.3 of across-intp sample in the same way, and v3.1 one
  event in 10000. Until they are corrected, `--engine=ebpf` and v3.3 agree
  on `llcmr` only where the limit is not reached.
