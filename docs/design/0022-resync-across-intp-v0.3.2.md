# ADR-0022 — Re-sync with across-intp v0.3.2: the same code on both sides

- **Status:** Accepted; implemented for 0.13.0
- **Date:** 2026-12-28
- **Deciders:** Lead maintainer
- **Supersedes:** [ADR-0019](0019-guest-llc-readings.md) as the current pin (its decisions stand)
- **Related:** [ADR-0018](0018-resync-across-intp-v0.2.4.md), [ADR-0021](0021-count-llc-events.md), [SYNC.md](../../SYNC.md), across-intp `DECISIONS.md` D31 to D60

## Context

Since the pin at `v0.2.6` the corrections went from intp to across-intp:
those of 0.11.0 to `v0.2.8`, those of 0.12.0 to `v0.3.0`, and those that
intp got after 0.12.0 to `v0.3.1` and `v0.3.2`. The pin stayed where it was. So SYNC.md
still named some thirty corrections as missing there, and step 5 of the
release gate compared intp with variants whose readings are known to be
wrong (across-intp D38).

## Decision

**1. Pin.** intp is synced with across-intp **`d07dd8fe8aa9`**, the commit
of the signed tag `v0.3.2` (2026-12-28).

**2. Audit** of what changed there since `e4b0e4cce1b2` (`v0.2.6`). "Has
it" means that intp carries the change already. Nothing had to be ported
to intp.

| Upstream change | intp |
| --- | --- |
| `v0.2.8`: wrong readings in v2, v2.1 and v3 to v3.3 (D34, D35) | Has it (0.11.0 and 0.12.0) |
| `v0.3.0`: the wrong readings that D38 lists, and those on AMD and ARM (D39, D42, D45) | Has it (0.12.0) |
| `v0.3.0`: a counter whose time falls behind is read again before it is taken for one that has ended (D45) | Has it (0.13.0) |
| `v0.3.1`: the counters of the whole host next to a program that counts a cgroup (D48), and a target that has ended (D49) | Has it (0.13.0) |
| `v0.3.1`: processes that v3 and v3.2 missed since Linux 7.0 (D50) | Does not apply: the BPF programs of intp follow a cgroup, not a list of processes |
| `v0.3.1`: what a program reads from a disk can take the cache (D51) | Has it (METRICS.md) |
| `v0.3.2`: the `membw_est` of a cgroup goes by a clock on each CPU (D59) | Has it (0.13.0) |
| The other entries, D31 to D60: experiments, figures, documents, the harness and releases | Does not apply (research) |

**3. Comparison of the sources.** The files of both sides were compared
without comments and layout, with the names of one side put in the place
of those of the other. The code that reads the counters of the kernel and
of the processor and makes the values from them is then the same. What
differs is around it:

- how a backend is registered, and what `--print-schema` and the messages
  of the start say about it;
- the eBPF backends of the portable metrics, which v3.3 has in its main
  loop;
- the list of the processes that a cgroup has at the start, which only v2,
  v3 and v3.2 need.

`intp_agg.bpf.{c,h}` are identical to those of v3.3, but for comments. For
this, two statements changed places in intp, and a constant that nothing
used is gone. The compiled programs do the same as before.

**4. Divergences at this pin.**

- *Open, to be ported.* None.
- *Kept, in values.* The upper limits: v2.1 and both engines of intp stop at
  99 where v3.3 stops at 100 (`llcmr`, `llcocc`), and v3.3 lets `mbw` pass
  100 unless it has `--clip-mbw`.
- *Kept, in use.* The rules of `--engine=auto` (ADR-0013, ADR-0017) and the
  place where the basis of `--cpu-norm` is reported (ADR-0014).
- *Closed.* All that SYNC.md listed for 0.12.0, and what ADR-0012 recorded:
  v2.1 also reads the cgroups below the target, and says when `llcmr` comes
  from the generic cache events and when the ceiling of `mbw` is a guess.

v3.1 still samples `llcmr`, one event in 10000, because bpftrace cannot
read a counter.

## Consequences

- Step 5 of the gate compares intp with variants that have its corrections.
  A difference above the tolerance is now a defect on one side, and not a
  known one of the variants.
- `INTP_ACROSS_DIR` has to be a checkout of `v0.3.2`.
- A correction in one repository is copied to the other with a change of
  names only. SYNC.md keeps a table of what went where.
- Validation: the full release gate passed against `v0.3.1` on a 2x Xeon
  Silver 4514Y host (kernel 7.3.8) on 2026-12-28, and step 5 again against
  `v0.3.2`. There, `mbw`, `llcmr` and `cpu` of the six pairs of programs were
  within 3 points of each other, and `llcocc` within 13; the limit is 15.
  Step 5 measures one program after the other, and the load holds more of the
  cache as time goes on. When the programs took turns, `llcocc` was within 5
  points.
