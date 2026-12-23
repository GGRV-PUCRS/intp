/* SPDX-License-Identifier: MIT */
/*
 * resctrl.h — thin wrapper over /sys/fs/resctrl for IntP backends.
 *
 * Ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/include/resctrl.h @ 2e87b30fc762
 *
 * resctrl is the cross-vendor cache/bandwidth monitoring API:
 *   Intel CMT/MBM (4.10+), AMD QoS (5.1+ for Rome+), ARM MPAM (6.19+).
 *
 * RMID is a scarce resource (typically 32-256 per system). To keep our
 * footprint small we use a single monitoring group per IntP run, named
 * after the run's PID, and assign every monitored task into it.
 */

#ifndef INTP_RESCTRL_H
#define INTP_RESCTRL_H

#include <sys/types.h>

#include <stddef.h>

#define RESCTRL_PATH_MAX 384

/* Mount /sys/fs/resctrl if needed and possible. Returns 0 on success or
 * if already mounted; -1 if not mountable (no perms / no kernel support). */
int resctrl_ensure_mounted(void);

/* Create a monitoring group "<name>" under /sys/fs/resctrl/mon_groups/.
 * Idempotent: returns 0 if it already exists. */
int resctrl_create_mongroup(const char *name);

/* Append PIDs, with their threads and descendants, to <group>/tasks. Returns
 * 0, or -1 when they all ended or when the kernel refuses one that is there
 * (a thread of another control group, or of another user). */
int resctrl_assign_pids(const char *name, const pid_t *pids, size_t n_pids);

/* One event of a group, as a backend last read it: a counter for each L3
 * cache (mon_data/mon_L3_*). All zero before the first reading. */
struct resctrl_counter;
struct resctrl_event {
	struct resctrl_counter *v;
	int n;
};

/* Read an event ("llc_occupancy", "mbm_total_bytes") in every L3 cache: what
 * the counters hold now, in bytes, and what they counted since the last
 * reading. Returns 0; or INTP_CORE_REBASED, with only *held, when what one of
 * them had counted is lost, since it started over or went away with its
 * cache; or -1 with errno, and the last reading stays, when a cache that gave
 * a count gives none, or when no cache gives one. */
int resctrl_read_event(const char *name, const char *file,
		       struct resctrl_event *ev, unsigned long long *held,
		       unsigned long long *counted);
void resctrl_event_free(struct resctrl_event *ev);

/* Remove monitoring group. Safe to call when it doesn't exist. */
int resctrl_remove_mongroup(const char *name);

/* RMID budget */
int resctrl_max_rmids(void);	/* num_rmids from info, -1 if unknown   */
int resctrl_rmids_in_use(void); /* count CTRL_MON + mon_groups, -1 err  */

/* Production hygiene (additions over the v2.1 origin):
 * - reap_stale removes mon_groups matching <prefix>*_<pid> whose owner
 *   pid is dead (crash recovery). Returns groups reaped, -1 on error.
 * - rmid_budget_ok returns 1 when allocating one more group stays
 *   within 75 % of num_rmids (or the budget is unknowable), 0 when the
 *   caller should fall through to a non-resctrl backend. */
int resctrl_reap_stale(const char *prefix);
int resctrl_rmid_budget_ok(void);

/* Make the mon_group <name> hold the TIDs of the <cgroup_path> subtree
 * (cgroup.threads, recursive) and no others. Picks up tasks that joined the
 * cgroup after init (an exec into a container, a cgroup migration) that RMID
 * fork-inheritance alone would miss, and gives back those that left it. Runs
 * on every call; <sample_idx> is unused. No-op when cgroup_path is NULL or
 * <name> is the root group. Returns 0, or -1 when a thread of the cgroup is
 * not in the group: one of another control group cannot join it. */
int resctrl_rescan_cgroup(const char *name, const char *cgroup_path,
			  int sample_idx);

/* Shared per-target monitoring group (addition over the v2.1 origin).
 *
 * mbm_total_bytes and llc_occupancy both live in ONE mon_group's
 * mon_data, and a task can be in only one RMID -- so the mbw and llcocc
 * backends must SHARE a single group per target. Otherwise each assigns
 * the cgroup/PID tasks to its own group and steals them from the other
 * (the loser's group ends up empty and reads 0). These calls keep one
 * refcounted group for the active target: the first backend to acquire
 * creates and populates it, the second reuses it, and it is removed
 * when the last releases.
 *
 *   acquire()  writes the group name to <out> and returns 0, or -1 if
 *              over the RMID budget / the group can't be created / a
 *              thread of the target cannot join it. With
 *              no pids and no cgroup it yields the root group (no RMID
 *              cost). Backends pass their target's pids/cgroup so this
 *              module stays decoupled from the core target type.
 *   rescan()   re-syncs a cgroup target's live members every sample, and
 *              returns -1 when one is left out; no-op for pid/system
 *              targets.
 *   release()  drops the refcount; removes the group at zero. */
int resctrl_target_group_acquire(const pid_t *pids, size_t n_pids,
				 const char *cgroup_path, char *out,
				 size_t out_sz);
int resctrl_target_group_rescan(const char *cgroup_path);
void resctrl_target_group_release(void);

#endif /* INTP_RESCTRL_H */
