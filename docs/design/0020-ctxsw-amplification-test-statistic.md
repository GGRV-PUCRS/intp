# ADR-0020 — ctxsw amplification test: medians of 1 s samples, a split baseline and a switch pair

- **Status:** Accepted
- **Date:** 2026-12-14
- **Deciders:** Lead maintainer
- **Supersedes:** —
- **Related:** [ADR-0017](0017-resync-across-intp-v0.2.3.md), [SYNC.md](../../SYNC.md), across-intp `DECISIONS.md` D11 and D30, `tests/regression/test-no-ctxsw-amplification.sh`

## Context

`tests/regression/test-no-ctxsw-amplification.sh` is the acceptance test
for SBAC-PAD 2026 §V-B: V3's ring-buffer consumer amplified the
system-wide context-switch rate 194-416x, and the counter-map design must
stay within 1.10. It is step 3 of the release gate. Until now it summed
the `cs` column of `vmstat 1` over 90 s of stress-ng alone and over 90 s
of stress-ng with the profiler, restarting stress-ng in between, and
divided the sums.

On 2026-12-14 the test failed three times on the 2x Xeon Silver 4514Y
host (kernel 7.3.8), at 1.21, 1.30 and 1.33, and passed when it ran
again. In each failure the sshd journal showed one ssh login more in the
profiler's window than in the baseline's. The logins came from the
gate's own coordination: lock polling and status checks over ssh. Three
facts made one login decide the verdict:

1. 8 cpu workers on 64 CPUs hardly switch. The windows measured the
   host's idle background, about 150 switches/s.
2. An ssh login to an Ubuntu host runs `pam_motd`, which runs
   `/etc/update-motd.d`: 1,500-4,000 switches within 1-3 s. One login
   more in one 90 s window moves the ratio of sums by 0.1-0.3.
3. On kernel 6.9 and later, a read of a resctrl `mon_data` file goes
   through `smp_call_on_cpu`: a kworker on a CPU of the domain does the
   read while the reader sleeps. intp reads `llcocc` from 2 L3 domains
   per sample, so it adds about 10 switches per 1 s sample, 5-10 % of
   that background, before any amplification. Earlier kernels read
   through an IPI, with no switch. The cost grows with the number of
   monitoring domains, one per L3 cache: one per socket on Intel without
   SNC, one per core complex on AMD EPYC.

across-intp's copies of the test run v3.2 and v3.3 with `--no-resctrl
--no-perf-events`, so they never paid the third cost. intp's copy runs
the default backend selection, which is how it found the perf wakeup
load of across-intp D11. Two smaller faults: vmstat's first row averages
since boot, and vmstat repeats its header every 21 rows into a pipe. The
sums survived both, but each window had 89 samples, not 90.

## Decision

The test keeps vmstat as the ground truth, the workloads and the limit
of 1.10. The measurement changes:

1. One stress-ng run spans the whole test. Next to the WORKLOAD workers
   (8 cpu workers by default), the reference load runs a switch pair
   paced at `SWITCH_FREQ` Hz, 500 by default. On the 4514Y host that
   pair adds about 2,000 switches/s, linear in the pace (250 Hz:
   about 1,200/s; 1 kHz: about 4,200/s), and its 1 s samples stay
   within a few percent of their median.
2. The baseline is split around the profiler: `DUR`/2 seconds before it
   starts, and `DUR`/2 seconds that begin `COOLDOWN` (5) seconds after
   it stops.
   The profiler's window lasts `DUR` seconds and starts `WARMUP`
   seconds after the profiler.
3. Each window is a series of 1 s samples: `vmstat -n`, the `cs` column
   found by name, the since-boot row dropped. ratio = median(with) /
   median(both halves), and the test passes at ratio ≤ 1.10.
4. The run is inconclusive, and fails, when the medians of the two
   halves differ by more than the limit, or when the baseline switches
   less than `SWITCH_FREQ` times per second (the pair did not run). It
   fails when the profiler is not running at the end of its window.
5. The RESULT line keeps `ratio=`, which `bisect-amplification.sh`
   reads. The output adds the medians of the halves, the sums and the
   profiler's own context switches per second.

`SWITCH_FREQ=0` restores the paper's reference load. `INTP_AMPL_SECONDS`
still sets `DUR`, and a run still takes about 3.7 minutes at the default.
across-intp ports the same test to v3.2 and v3.3 (D30).

## Consequences

Measured on the 4514Y host, intp 0.10.1 sources, `DUR` = 90 s:

| Run | Baseline median (first, second half) | With the profiler | Ratio of medians | Ratio of sums |
|---|---|---|---|---|
| Quiet host | 2,144.5/s (2,147, 2,143) | 2,153/s | 1.004 | 1.000 |
| Two ssh logins in the profiler's window | 2,145/s (2,147, 2,143) | 2,157.5/s | 1.006 | 1.034 |
| `SWITCH_FREQ=0`, quiet host | 145/s (147, 145) | 152/s | 1.048 | 1.041 |
| A bpftrace loop that drains one record per `sched_switch`, in place of intp | 2,143.5/s (2,153, 2,142) | 313,123/s | 146, fails | 143 |
| `/bin/true` in place of intp, `DUR` = 20 s | 2,153/s (2,153, 2,153) | 2,137.5/s | 0.993 | 0.998 |

intp's own threads switched 3.0-3.1 times per second in every run. The
`/bin/true` run exits 1 because no profiler runs in its window;
`bisect-amplification.sh` still reads its ratio. With the old test, one
login more in the profiler's window read 1.30 on the same day.

- A burst from outside the test no longer decides the verdict. The
  median does not move while fewer than half of a window's samples are
  disturbed, and slow drift shows up in both halves of the baseline.
- The limit now applies to the reference rate of the workload, not to
  the idle background of the host. The test flags an added rate above
  about 215 switches/s on the 4514Y host, where it flagged about 15/s
  before. The classes it is meant for stay far above that: V3's
  draining loop (194-416x), the per-overflow perf wakeups of across-intp
  D11 (6,700 switches/s more on a hybrid laptop, ratio 6.84), and a
  bpftrace loop that drains one record per `sched_switch` (table).
- The profiler's fixed cost per sample is reported, not limited. With
  `SWITCH_FREQ=0` the test measures it against the host's background,
  as before (table).
- A run fails as inconclusive when the host's background moves by more
  than 10 % of the reference rate between the two halves of the
  baseline, instead of failing or passing by chance.

## Alternatives considered

- **Keep the sums and keep the host quiet during step 3.** No ssh
  logins during the windows, and `pam_motd` removed from sshd's PAM
  stack on the gate host. It depends on every party that shares the
  host, and the profiler's fixed cost left a margin of a few percent.
  Not logging in to a host while it measures is still good practice:
  a wait for its lock should not ssh in every minute.
- **A trimmed mean instead of the median.** Equally robust to bursts,
  with one more parameter.
- **An allowance per sample from the number of resctrl domains.** Ties
  the test to intp's backend selection and to kernel internals.
- **Several on/off cycles of the profiler.** More starts and stops
  inside the windows; the split baseline cancels linear drift at no
  extra time.
