# ADR-0015 — Per-cgroup eBPF `blk`: request owner, else submitter

- **Status:** Accepted
- **Date:** 2026-12-11
- **Deciders:** Lead maintainer
- **Supersedes:** —
- **Amends:** [ADR-0013](0013-engines-and-resync-v0.2.1.md) (`--engine=ebpf` no longer reproduces v3.3 for per-cgroup `blk`)
- **Amended by:** [ADR-0017](0017-resync-across-intp-v0.2.3.md) (across-intp v0.2.3 ported this rule into v3.3; it is no longer a divergence)
- **Related:** [ADR-0006](0006-cgroup-and-vm-attribution.md), [ADR-0010](0010-metric-semantic-models.md), [SYNC.md](../../SYNC.md), across-intp `docs/DECISIONS-container.md` C7

## Context

across-intp v3.3 measures `blk` as summed request service time
(`block_rq_complete` − `block_rq_issue`) over the interval (C7). For a
cgroup target it charges a request to the target when the task current
at `block_rq_complete` passes the cgroup gate, and it adds writeback
bytes from `block_bio_complete`. Completion runs in interrupt context,
so the current task is whatever the CPU was running. On a SAS RAID
controller under buffered writes, a cgroup that kept the disk 95 % busy
read 1.4 %.

Moving the check to `block_rq_issue` is not enough. `block_rq_issue`
fires in `blk_mq_start_request`, in whichever context runs the hardware
queue. Once an I/O scheduler (mq-deadline, the default on SATA, SAS and
RAID) or a busy queue defers dispatch, that context is another cgroup's
submitter or a kblockd worker. The issuing task would then charge other
cgroups' requests to the target and drop the target's own requests.

The kernel's own answer is the request owner,
`bio->bi_blkg->blkcg`: the cgroup the io controller charges, writeback
included. The blkcg is the nearest cgroup with its own io css, so it
can name the target or one of its descendants only when the io
controller is enabled on the target. A systemd slice without
`IOAccounting` does not have it.

## Decision

A request's membership in the target is decided once, at
`block_rq_issue`, and carried to `block_rq_complete` in `rq_start`,
keyed by the `struct request` pointer (`tp_btf`). The C7 unit and the
system-wide `agg_global` path do not change.

1. **Owner, when the target has its own io css.** The loader reads
   `<target>/cgroup.controllers` once at attach and sets
   `intp_config.target_has_io` when `io` is listed. The flag uses a byte
   of the former padding, so the struct stays 16 bytes. With the flag
   set, a request that has a bio and a blkg is decided by its owner
   alone. An owner above the target's level, or outside its subtree,
   is another cgroup's I/O, whoever issues it.
2. **Submitter, otherwise.** Without the flag (the blkcg is an ancestor),
   or for requests without a bio or blkg (flushes), the submitter
   decides. `tp_btf/block_rq_insert` runs in the submitting task (on
   submission or plug flush) and stamps the submitter's cgroup match
   into the request's `rq_start` entry. A request that bypasses insert
   on the direct-issue path is issued by its submitter, so the
   issue-time current is used for it. Two bypasses do not follow that
   rule (see Consequences): the per-queue flush request and dm-rq
   clones. Writeback from such a target is submitted by a kernel
   worker and stays unattributable. The target has no `io.stat` in that
   case either.
3. **`--exact`.** A descendant without its own io css inherits the
   target's blkg, so an owner equal to the target does not prove that
   the request came from the leaf. When the submitter stamp shows a task
   (not a kernel thread) in a strict descendant of the target, the
   request is not charged. Other submitters, including kernel threads
   doing writeback, keep the owner's verdict. Residual: writeback of
   pages dirtied in such a descendant is still charged to the leaf.
4. **Lifecycle and bounds.** `block_rq_requeue` marks the entry so the
   re-insert or re-issue from kblockd keeps the original submitter.
   `block_rq_merge` deletes the entry of the request merged away, which
   is freed without completing. `block_rq_complete` deletes the entry as
   before. Request pointers come from preallocated tag sets. An entry
   that still leaks (a request freed with none of these events) is
   overwritten by the next insert or issue of the same pointer, so the
   existing 16384-entry hash holds at most one entry per request. The
   blk programs attach as a group: `INTP_EBPF_BLK` needs all five. The
   five tracepoints take `(struct request *)` (plus status and bytes for
   complete) on 5.15, 6.8 and 7.x.
5. **Introspection.** `--print-schema` reports `attribution` for the
   eBPF `blk` backend under a cgroup target: `request_owner` or
   `submitter`.

This is an intentional divergence from across-intp v3.3, recorded in
SYNC.md. `--engine=ebpf` reproduces v3.3 for every metric except
per-cgroup `blk`. The system-wide `blk` reading is unchanged.

## Consequences

- Per-cgroup eBPF `blk` agrees with the kernel's io accounting when the
  target has its io controller, including writeback and requests
  dispatched by other contexts under an I/O scheduler.
- Without the io controller on the target, direct and synchronous I/O
  is attributed to the submitter and buffered writeback is not. Enable
  the controller (`IOAccounting=yes` for systemd units) for full
  attribution.
- Remaining gaps: data requests of a flush sequence and requests
  requeued around insert can reach issue from a kblockd worker without a
  stamp. With the io controller on the target, the owner still decides.
  Without it, they are not charged.
- The preflush of an fsync (the per-queue `flush_rq`, which has no bio)
  is queued by `blk_kick_flush` and issued from a kblockd worker without
  passing `block_rq_insert`, so its service time is never charged to a
  target, with or without the io controller. On disks with a volatile
  write cache this under-reads fsync-heavy targets.
- dm-rq clone requests (request-based device mapper, e.g. multipath) go
  through `blk_insert_cloned_request` and are issued without
  `block_rq_insert`, from whichever task dispatches the dm queue. With
  the io controller on the target the owner decides; without it they
  are charged to that dispatching task's cgroup.
- Cross-variant parity for per-cgroup `blk` between `--engine=ebpf` and
  v3.3 is no longer expected where v3.3 misattributes (deferred dispatch,
  writeback). `xval.sh` already reports `blk` without failing on it.
- A future re-sync must keep this divergence or adopt an equivalent
  upstream fix.
