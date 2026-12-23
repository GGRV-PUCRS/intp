/* SPDX-License-Identifier: MIT */
/*
 * resctrl.c — monitoring group lifecycle and counter aggregation.
 *
 * Ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/src/resctrl.c @ 2e87b30fc762
 *
 * Every backend that uses resctrl (mbw, llcocc) goes through this module.
 * Multi-domain summing matters: modern Xeon SP and EPYC expose one
 * mon_L3_NN per L3 cache instance (per socket on Xeon, per CCX on EPYC).
 */

#include "resctrl.h"

#include <sys/mount.h>
#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../core/core.h"
#include "procutil.h"

#define RESCTRL_ROOT "/sys/fs/resctrl"

static int dir_exists(const char *p)
{
	char buf[RESCTRL_PATH_MAX];
	struct stat s;

	return stat(procutil_path(p, buf, sizeof(buf)), &s) == 0 &&
	       S_ISDIR(s.st_mode);
}

int resctrl_ensure_mounted(void)
{
	if (dir_exists(RESCTRL_ROOT "/info") ||
	    dir_exists(RESCTRL_ROOT "/mon_groups"))
		return 0;
	if (!dir_exists(RESCTRL_ROOT))
		return -1;
	if (geteuid() != 0)
		return -1;
	if (mount("resctrl", RESCTRL_ROOT, "resctrl", 0, NULL) == 0)
		return 0;
	return -1;
}

/* Special sentinel: when name is "<root>", target the resctrl root group
 * itself instead of a child mon_group. The root group's tasks file already
 * contains every task by default, so its mon_data captures system-wide
 * bandwidth/occupancy. Lifecycle ops (create/remove/assign) on "<root>"
 * are no-ops, which lets the rest of the v2 code stay name-keyed. */
#define RESCTRL_ROOT_SENTINEL "<root>"

static int is_root_group(const char *name)
{
	return name && strcmp(name, RESCTRL_ROOT_SENTINEL) == 0;
}

static void group_dir(const char *name, char *out, size_t outsz)
{
	if (is_root_group(name))
		snprintf(out, outsz, "%s", RESCTRL_ROOT);
	else
		snprintf(out, outsz, "%s/mon_groups/%s", RESCTRL_ROOT, name);
}

static void group_mon_data(const char *name, char *out, size_t outsz)
{
	if (is_root_group(name))
		snprintf(out, outsz, "%s/mon_data", RESCTRL_ROOT);
	else
		snprintf(out, outsz, "%s/mon_groups/%s/mon_data", RESCTRL_ROOT,
			 name);
}

int resctrl_create_mongroup(const char *name)
{
	if (!name || !*name)
		return -1;
	if (resctrl_ensure_mounted() != 0)
		return -1;
	/* Root group is implicit — never mkdir RESCTRL_ROOT. */
	if (is_root_group(name))
		return dir_exists(RESCTRL_ROOT "/mon_data") ? 0 : -1;

	char dir[RESCTRL_PATH_MAX], buf[RESCTRL_PATH_MAX];

	group_dir(name, dir, sizeof(dir));
	if (mkdir(procutil_path(dir, buf, sizeof(buf)), 0755) == 0)
		return 0;
	if (errno == EEXIST)
		return 0;
	return -1;
}

struct pid_list {
	pid_t *v;
	size_t n, cap;
};

/* Append a process that the list does not have yet. */
static int pid_list_add(struct pid_list *l, pid_t pid)
{
	for (size_t i = 0; i < l->n; i++)
		if (l->v[i] == pid)
			return 0;
	if (l->n == l->cap) {
		size_t cap = l->cap ? 2 * l->cap : 256;
		pid_t *v = realloc(l->v, cap * sizeof(*v));

		if (!v)
			return -1;
		l->v = v;
		l->cap = cap;
	}
	l->v[l->n++] = pid;
	return 0;
}

/* Append root and every transitive descendant TGID currently visible in
 * /proc, breadth-first via /proc/<pid>/task/<tid>/children. A process that
 * is in the list already came with its descendants.
 *
 * Why this exists: resctrl auto-inherits the mon_group on fork only AFTER
 * a task is in the group. Workloads such as stress-ng --cache 24 fork
 * their stressor children before the profiler attaches, so writing only
 * the parent PID into tasks misses every child and mbw/llcocc read 0.
 * Walking the pre-existing tree closes that gap. New forks after this
 * point still inherit through the kernel's normal path. */
static int collect_tree_via_proc(pid_t root, struct pid_list *l)
{
	size_t next = l->n;
	int rc = pid_list_add(l, root);

	while (rc == 0 && next < l->n) {
		pid_t pid = l->v[next++];
		char taskdir[64];

		snprintf(taskdir, sizeof(taskdir), "/proc/%d/task", (int)pid);

		DIR *td = procutil_opendir(taskdir);

		if (!td)
			continue;

		struct dirent *e;

		while ((e = readdir(td)) != NULL) {
			if (e->d_name[0] == '.')
				continue;

			char children_path[320];

			snprintf(children_path, sizeof(children_path),
				 "/proc/%d/task/%s/children", (int)pid,
				 e->d_name);

			FILE *cf = procutil_open(children_path);

			if (!cf)
				continue;

			int child;

			while (rc == 0 && fscanf(cf, "%d", &child) == 1)
				rc = pid_list_add(l, (pid_t)child);
			fclose(cf);
		}
		closedir(td);
	}
	return rc;
}

/* Write one ID to a tasks file, which takes one per write on older kernels.
 * Returns 1, 0 when the thread is gone, or -1 when the kernel refuses it: a
 * thread of another control group cannot join a monitoring group of this
 * one, and only root can move those of another user. */
static int write_task(const char *path, pid_t tid)
{
	char buf[RESCTRL_PATH_MAX];
	FILE *f = fopen(procutil_path(path, buf, sizeof(buf)), "w");

	if (!f)
		return -1;
	fprintf(f, "%d\n", (int)tid);
	if (fclose(f) == 0)
		return 1;
	return errno == ESRCH ? 0 : -1;
}

int resctrl_assign_pids(const char *name, const pid_t *pids, size_t n_pids)
{
	if (!name || !pids || n_pids == 0)
		return -1;
	/* Root group is system-wide by default; nothing to assign. */
	if (is_root_group(name))
		return 0;

	char tasks[RESCTRL_PATH_MAX];

	snprintf(tasks, sizeof(tasks), "%s/mon_groups/%s/tasks", RESCTRL_ROOT,
		 name);

	/* Expand each input PID to its transitive descendant tree, then write
	 * every thread of every process. Threads aren't auto-tracked when only
	 * the leader's TID is written (resctrl is per-TID), so we iterate
	 * /proc/<pid>/task entries for each process leader. */
	struct pid_list all = {0};

	for (size_t i = 0; i < n_pids; i++) {
		if (collect_tree_via_proc(pids[i], &all) != 0) {
			free(all.v);
			return -1;
		}
	}

	int accepted = 0, refused = 0; /* errno of a refusal */

	for (size_t i = 0; i < all.n; i++) {
		char taskdir[64];

		snprintf(taskdir, sizeof(taskdir), "/proc/%d/task",
			 (int)all.v[i]);

		DIR *td = procutil_opendir(taskdir);
		struct dirent *e;

		if (!td) {
			/* Both mean that it ended. */
			if (errno != ENOENT && errno != ESRCH)
				refused = errno;
			continue;
		}
		while ((e = readdir(td)) != NULL) {
			int tid = atoi(e->d_name);
			int rc = tid > 0 ? write_task(tasks, tid) : 0;

			accepted += rc > 0;
			if (rc < 0)
				refused = errno;
		}
		closedir(td);
	}
	free(all.v);
	if (accepted > 0 && !refused)
		return 0;
	errno = refused ? refused : ESRCH;
	return -1;
}

struct resctrl_counter {
	ino_t id; /* of its file: no other group or cache gets the same */
	unsigned long long v;
};

/* Returns 1, 0 for one that has no count, or -1 with errno. */
static int read_counter(const char *path, struct resctrl_counter *c)
{
	FILE *f = procutil_open(path);
	struct stat sb;
	char word[16];
	int rc = -1;

	if (!f)
		return -1;
	if (fstat(fileno(f), &sb) == 0) {
		c->id = sb.st_ino;
		if (fscanf(f, "%llu", &c->v) == 1)
			rc = 1;
		else if (fscanf(f, "%15s", word) == 1 &&
			 strcmp(word, "Unavailable") == 0)
			rc = 0;
		else
			errno = ENODATA; /* "Error" */
	}
	fclose(f);
	return rc;
}

static const struct resctrl_counter *
find_counter(const struct resctrl_event *ev, ino_t id)
{
	for (int i = 0; i < ev->n; i++)
		if (ev->v[i].id == id)
			return &ev->v[i];
	return NULL;
}

/* The counters of one group. Some CPUs (AMD) have no count for a cache where
 * the group has moved nothing yet ("Unavailable"), and that is no failure.
 * For a cache that had a count, it means that this one is lost. */
static int read_counters(const char *base, const char *file,
			 const struct resctrl_event *last,
			 struct resctrl_event *now)
{
	DIR *d = procutil_opendir(base);
	struct dirent *e;
	int rc = 0;

	if (!d)
		return -1;
	while (rc == 0 && (e = readdir(d)) != NULL) {
		char p[RESCTRL_PATH_MAX];
		struct resctrl_counter c;

		if (strncmp(e->d_name, "mon_L3_", 7) != 0)
			continue;
		snprintf(p, sizeof(p), "%.200s/%.32s/%.64s", base, e->d_name,
			 file);

		int got = read_counter(p, &c);

		if (got < 0) {
			rc = -1;
		} else if (got == 0) {
			if (find_counter(last, c.id)) {
				errno = ENODATA;
				rc = -1;
			}
		} else {
			struct resctrl_counter *v =
				realloc(now->v,
					(size_t)(now->n + 1) * sizeof(*v));

			if (v) {
				v[now->n++] = c;
				now->v = v;
			} else {
				rc = -1;
			}
		}
	}
	closedir(d);
	return rc;
}

int resctrl_read_event(const char *name, const char *file,
		       struct resctrl_event *ev, unsigned long long *held,
		       unsigned long long *counted)
{
	char base[RESCTRL_PATH_MAX];
	struct resctrl_event now = {0};

	group_mon_data(name, base, sizeof(base));

	int rc = read_counters(base, file, ev, &now);

	if (rc == 0 && now.n == 0) {
		errno = ENODATA;
		rc = -1;
	}
	if (rc != 0) {
		free(now.v);
		return -1;
	}

	int kept = 0;

	*held = 0;
	*counted = 0;
	for (int i = 0; i < now.n; i++) {
		const struct resctrl_counter *c = find_counter(ev, now.v[i].id);
		/* A group of intp starts at 0. What another one counted
		 * before its first number is not of this time only. */
		unsigned long long from = c ? c->v : 0, n;

		if (c)
			kept++;
		else if (is_root_group(name))
			rc = INTP_CORE_REBASED;
		*held += now.v[i].v;
		if (intp_core_count(&from, now.v[i].v, &n) != 0)
			rc = INTP_CORE_REBASED;
		else
			*counted += n;
	}
	if (kept < ev->n)
		rc = INTP_CORE_REBASED;
	free(ev->v);
	*ev = now;
	return rc;
}

void resctrl_event_free(struct resctrl_event *ev)
{
	free(ev->v);
	*ev = (struct resctrl_event){0};
}

int resctrl_remove_mongroup(const char *name)
{
	/* Never rmdir the root resctrl mountpoint. */
	if (is_root_group(name))
		return 0;

	char dir[RESCTRL_PATH_MAX], buf[RESCTRL_PATH_MAX];

	group_dir(name, dir, sizeof(dir));
	if (rmdir(procutil_path(dir, buf, sizeof(buf))) == 0)
		return 0;
	if (errno == ENOENT)
		return 0;
	return -1;
}

int resctrl_max_rmids(void)
{
	FILE *f = procutil_open(RESCTRL_ROOT "/info/L3_MON/num_rmids");

	if (!f)
		return -1;

	long v = 0;
	int n = fscanf(f, "%ld", &v);

	fclose(f);
	return n == 1 ? (int)v : -1;
}

int resctrl_rmids_in_use(void)
{
	DIR *d = procutil_opendir(RESCTRL_ROOT "/mon_groups");

	if (!d)
		return -1;

	int count = 0;
	struct dirent *e;

	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		count++;
	}
	closedir(d);
	return count;
}

/* ---- production hygiene additions (not in the v2.1 origin) ----------
 *
 * RMIDs are scarce and a mon_group leaked by a crashed profiler holds
 * one until someone rmdirs it. The two helpers below implement the
 * release-plan RMID policy: reap our own stale groups on startup, and
 * refuse to allocate beyond a 75 % budget so intp never starves
 * co-resident resctrl users (the co-existence policy documented in the
 * SBAC-PAD campaign notes).
 */

int resctrl_reap_stale(const char *prefix)
{
	if (!prefix || !*prefix)
		return -1;

	DIR *d = procutil_opendir(RESCTRL_ROOT "/mon_groups");

	if (!d)
		return -1;

	size_t plen = strlen(prefix);
	int reaped = 0;
	struct dirent *e;

	while ((e = readdir(d)) != NULL) {
		if (strncmp(e->d_name, prefix, plen) != 0)
			continue;

		/* Group names end in "_<pid>" (see the mbw/llcocc
		 * backends). A dead owner means the group leaked. */
		const char *us = strrchr(e->d_name, '_');

		if (!us)
			continue;

		char *end;
		long pid = strtol(us + 1, &end, 10);

		if (end == us + 1 || *end != '\0' || pid <= 0)
			continue;
		if (pid == (long)getpid())
			continue;
		if (kill((pid_t)pid, 0) == 0 || errno != ESRCH)
			continue; /* owner alive (or unknowable) */

		if (resctrl_remove_mongroup(e->d_name) == 0)
			reaped++;
	}
	closedir(d);
	return reaped;
}

int resctrl_rmid_budget_ok(void)
{
	int max = resctrl_max_rmids();
	int used = resctrl_rmids_in_use();

	/* Unknown budget (no info dir / no mon_groups dir): do not
	 * block — the subsequent mkdir simply fails if the kernel is
	 * actually out of RMIDs. */
	if (max <= 0 || used < 0)
		return 1;
	return (used + 1) * 4 <= max * 3; /* used+1 ≤ 75 % of max */
}

/* Every call makes the group hold the threads of the cgroup subtree and no
 * others. A task forked inside the group inherits its RMID, but one that
 * enters the cgroup from outside (an exec into a container, a shell that
 * writes cgroup.procs) does not, and mbm_total_bytes and llc_occupancy miss
 * it until it is written. One that leaves the cgroup takes the RMID along,
 * as a login session that sshd starts, and goes back to the default group.
 * The old cadence (every 5th call after the first 5) missed most of a query
 * loop whose processes lived 1-6 s. Writes only the TIDs that changed. */
int resctrl_rescan_cgroup(const char *name, const char *cgroup_path,
			  int sample_idx)
{
	(void)sample_idx;
	if (!name || !cgroup_path || is_root_group(name))
		return 0;

	char tasks[RESCTRL_PATH_MAX];
	pid_t *have, *want, *diff = NULL;
	int refused = 0;

	snprintf(tasks, sizeof(tasks), "%s/mon_groups/%s/tasks", RESCTRL_ROOT,
		 name);

	/* The group first: a thread that starts in between is in the second
	 * list too, and does not look like one that left. */
	int n_have = procutil_read_all_ids(tasks, &have);
	int n_want = procutil_read_all_cgroup_threads(cgroup_path, &want);

	if (n_have >= 0 && n_want >= 0)
		diff = malloc((size_t)(n_have + n_want + 1) * sizeof(*diff));
	if (diff) {
		size_t h = (size_t)n_have, w = (size_t)n_want;
		size_t n = procutil_ids_missing(have, h, want, w, diff, w);

		/* 0 is a thread of another PID namespace. */
		for (size_t i = 0; i < n; i++) {
			if (diff[i] <= 0)
				refused = ESRCH;
			else if (write_task(tasks, diff[i]) < 0)
				refused = errno;
		}
		n = procutil_ids_missing(want, w, have, h, diff, h);
		for (size_t i = 0; i < n; i++)
			write_task(RESCTRL_ROOT "/tasks", diff[i]);
	}

	int rc = diff && !refused ? 0 : -1;

	free(diff);
	free(want);
	free(have);
	if (refused)
		errno = refused;
	return rc;
}

/* ---- shared per-target monitoring group (mbw + llcocc) ----------------- */

#define RDT_GROUP_PREFIX "intp_v2_rdt"

static struct {
	char name[64];
	int refcount;
	int is_root;
	int rescan_n;
} g_tgt;

int resctrl_target_group_acquire(const pid_t *pids, size_t n_pids,
				 const char *cgroup_path, char *out,
				 size_t out_sz)
{
	if (g_tgt.refcount > 0) {
		/* Reuse the group the first backend already created so mbw
		 * and llcocc read the same RMID instead of stealing the
		 * target's tasks from each other. */
		snprintf(out, out_sz, "%s", g_tgt.name);
		g_tgt.refcount++;
		return 0;
	}

	if (n_pids > 0 || cgroup_path) {
		/* Production hygiene: reap groups leaked by a crashed run,
		 * then respect the 75 % RMID budget (fall through to a
		 * non-resctrl backend when over). */
		resctrl_reap_stale(RDT_GROUP_PREFIX);
		if (!resctrl_rmid_budget_ok()) {
			errno = ENOSPC;
			return -1;
		}
		snprintf(g_tgt.name, sizeof(g_tgt.name), "%s_%d",
			 RDT_GROUP_PREFIX, (int)getpid());
		if (resctrl_create_mongroup(g_tgt.name) != 0)
			return -1;
		/* What a process of a cgroup started may be in another cgroup
		 * by now. */
		if ((cgroup_path
			     ? resctrl_rescan_cgroup(g_tgt.name, cgroup_path, 0)
			     : resctrl_assign_pids(g_tgt.name, pids, n_pids)) !=
		    0) {
			static bool told;

			if (!told)
				fprintf(stderr,
					"intp: a thread of the target cannot "
					"join a resctrl monitoring group; mbw "
					"and llcocc do not use resctrl\n");
			told = true;
			resctrl_remove_mongroup(g_tgt.name);
			return -1;
		}
		g_tgt.is_root = 0;
	} else {
		snprintf(g_tgt.name, sizeof(g_tgt.name), "%s",
			 RESCTRL_ROOT_SENTINEL);
		if (resctrl_create_mongroup(g_tgt.name) != 0)
			return -1;
		g_tgt.is_root = 1;
	}

	g_tgt.rescan_n = 0;
	g_tgt.refcount = 1;
	snprintf(out, out_sz, "%s", g_tgt.name);
	return 0;
}

int resctrl_target_group_rescan(const char *cgroup_path)
{
	if (g_tgt.refcount <= 0 || g_tgt.is_root)
		return 0;
	return resctrl_rescan_cgroup(g_tgt.name, cgroup_path, g_tgt.rescan_n++);
}

void resctrl_target_group_release(void)
{
	if (g_tgt.refcount <= 0)
		return;
	if (--g_tgt.refcount == 0) {
		if (!g_tgt.is_root)
			resctrl_remove_mongroup(g_tgt.name);
		g_tgt.name[0] = '\0';
		g_tgt.rescan_n = 0;
	}
}
