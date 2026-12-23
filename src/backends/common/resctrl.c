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
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../core/core.h"
#include "perfev.h"
#include "procutil.h"

#define RESCTRL_ROOT	 "/sys/fs/resctrl"
#define RESCTRL_PATH_MAX 384
#define RDT_GROUP_PREFIX "intp_v2_rdt"

/* Control groups, by the names of their directories. "." is the default one,
 * and the path of a file in it is right with that name too. */
struct ctrl_list {
	char (*v)[NAME_MAX + 1];
	int n;
};

struct pid_list {
	pid_t *v;
	size_t n, cap;
};

/* The kernel lets a thread into the monitoring groups of its own control group
 * only. intp has one, always of the same name, in each control group that has
 * a thread of the target. For the whole host it makes none and reads the
 * control groups themselves. */
static struct {
	struct ctrl_list ctrl;
	char name[32];
	bool host;
	int refcount;

	/* The target, as acquire() got it. */
	const pid_t *pids;
	size_t n_pids;
	const char *cgroup_path;

	/* Its threads when the groups were last looked at. */
	struct pid_list last;
	unsigned long long last_at; /* in clock ticks since boot */
	bool left_out;		    /* one was in none of the groups then */
	unsigned int gaps; /* so many times one was found out of them */
} g_tgt;

/* The path of a file of a control group. */
static void in_ctrl(char *out, const char *ctrl, const char *file)
{
	snprintf(out, RESCTRL_PATH_MAX, "%s/%s/%s", RESCTRL_ROOT, ctrl, file);
}

/* The path of a file of what intp reads in a control group. */
static void in_group(char *out, const char *ctrl, const char *file)
{
	if (g_tgt.host)
		in_ctrl(out, ctrl, file);
	else
		snprintf(out, RESCTRL_PATH_MAX, "%s/%s/mon_groups/%s/%s",
			 RESCTRL_ROOT, ctrl, g_tgt.name, file);
}

static int dir_exists(const char *p)
{
	char buf[RESCTRL_PATH_MAX];
	struct stat s;

	return stat(procutil_path(p, buf, sizeof(buf)), &s) == 0 &&
	       S_ISDIR(s.st_mode);
}

/* Mount /sys/fs/resctrl if needed and possible. Returns 0 on success or
 * if already mounted; -1 if not mountable (no perms / no kernel support). */
static int resctrl_ensure_mounted(void)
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

static int ctrl_add(struct ctrl_list *l, const char *name)
{
	char(*v)[NAME_MAX + 1] = realloc(l->v, (size_t)(l->n + 1) * sizeof(*v));

	if (!v)
		return -1;
	snprintf(v[l->n], sizeof(v[l->n]), "%s", name);
	l->v = v;
	l->n++;
	return 0;
}

/* Every control group: the directories that have monitoring groups. The
 * default one is the last. */
static int control_groups(struct ctrl_list *l)
{
	DIR *d = procutil_opendir(RESCTRL_ROOT);
	struct dirent *e;
	int rc = 0;

	if (!d)
		return -1;
	while (rc == 0 && (e = readdir(d)) != NULL) {
		char groups[RESCTRL_PATH_MAX];

		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
			continue;
		in_ctrl(groups, e->d_name, "mon_groups");
		if (dir_exists(groups))
			rc = ctrl_add(l, e->d_name);
	}
	closedir(d);
	return rc != 0 ? rc : ctrl_add(l, ".");
}

static int pid_list_append(struct pid_list *l, const pid_t *v, size_t n)
{
	if (l->cap - l->n < n) {
		size_t cap = 2 * l->cap + n + 256;
		pid_t *bigger = realloc(l->v, cap * sizeof(*bigger));

		if (!bigger)
			return -1;
		l->v = bigger;
		l->cap = cap;
	}
	if (n > 0)
		memcpy(l->v + l->n, v, n * sizeof(*v));
	l->n += n;
	return 0;
}

/* Append a process that the list does not have yet. */
static int pid_list_add(struct pid_list *l, pid_t pid)
{
	for (size_t i = 0; i < l->n; i++)
		if (l->v[i] == pid)
			return 0;
	return pid_list_append(l, &pid, 1);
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

/* The threads of the target: for a cgroup those of all below it too, for
 * processes those of their descendants too. What a process of a cgroup started
 * may be in another cgroup by now. */
static int target_threads(const pid_t *pids, size_t n_pids,
			  const char *cgroup_path, pid_t **out)
{
	struct pid_list all = {0};
	int rc = 0;

	if (cgroup_path)
		return procutil_read_all_cgroup_threads(cgroup_path, out);
	for (size_t i = 0; rc == 0 && i < n_pids; i++)
		rc = collect_tree_via_proc(pids[i], &all);
	if (rc == 0)
		rc = perfev_target_threads(all.v, (int)all.n, out);
	free(all.v);
	return rc;
}

/* Write one ID to a tasks file, which takes one per write on older kernels.
 * It appends, for the plain files of the unit tests. Returns 1, 0 when the
 * thread is gone, or -1 when the kernel refuses it: only root can move those
 * of another user, and one may have changed to another control group. */
static int write_task(const char *path, pid_t tid)
{
	char buf[RESCTRL_PATH_MAX];

	if (tid <= 0) {
		/* One of another PID namespace; 0 is intp for the kernel. */
		errno = ESRCH;
		return -1;
	}

	FILE *f = fopen(procutil_path(path, buf, sizeof(buf)), "a");

	if (!f)
		return -1;
	fprintf(f, "%d\n", (int)tid);
	if (fclose(f) == 0)
		return 1;
	return errno == ESRCH ? 0 : -1;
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

static int add_counter(struct resctrl_event *ev, struct resctrl_counter c)
{
	struct resctrl_counter *v =
		realloc(ev->v, (size_t)(ev->n + 1) * sizeof(*v));

	if (!v)
		return -1;
	v[ev->n++] = c;
	ev->v = v;
	return 0;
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
		char p[RESCTRL_PATH_MAX + 64];
		struct resctrl_counter c;

		if (strncmp(e->d_name, "mon_L3_", 7) != 0)
			continue;
		snprintf(p, sizeof(p), "%s/%.32s/%s", base, e->d_name, file);

		int got = read_counter(p, &c);

		if (got > 0) {
			rc = add_counter(now, c);
		} else if (got < 0) {
			rc = -1;
		} else if (find_counter(last, c.id)) {
			errno = ENODATA;
			rc = -1;
		}
	}
	closedir(d);
	return rc;
}

/* The whole host is every control group, and they come and go. The count of
 * one has those of its monitoring groups in it, so these are in the list too,
 * with a count of 0: what one of them had counted goes away with it. */
static int list_host(struct resctrl_event *now)
{
	struct ctrl_list l = {0};
	int rc = control_groups(&l);

	for (int i = 0; rc == 0 && i < l.n; i++) {
		char groups[RESCTRL_PATH_MAX];
		struct dirent *e;

		in_ctrl(groups, l.v[i], "mon_groups");

		DIR *d = procutil_opendir(groups);

		while (rc == 0 && d && (e = readdir(d)) != NULL) {
			struct resctrl_counter c = {.id = e->d_ino};

			if (e->d_name[0] != '.')
				rc = add_counter(now, c);
		}
		if (d)
			closedir(d);
	}
	free(g_tgt.ctrl.v);
	g_tgt.ctrl = l;
	return rc;
}

int resctrl_read_event(const char *file, struct resctrl_event *ev,
		       unsigned long long *held, unsigned long long *counted)
{
	struct resctrl_event now = {.gaps = g_tgt.gaps};
	int rc = g_tgt.host ? list_host(&now) : 0;
	int groups = now.n;

	for (int i = 0; rc == 0 && i < g_tgt.ctrl.n; i++) {
		char base[RESCTRL_PATH_MAX];

		in_group(base, g_tgt.ctrl.v[i], "mon_data");
		rc = read_counters(base, file, ev, &now);
	}
	if (rc == 0 && now.n == groups) {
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
		else if (g_tgt.host && i >= groups)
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

static int resctrl_max_rmids(void)
{
	FILE *f = procutil_open(RESCTRL_ROOT "/info/L3_MON/num_rmids");

	if (!f)
		return -1;

	long v = 0;
	int n = fscanf(f, "%ld", &v);

	fclose(f);
	return n == 1 ? (int)v : -1;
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

/* Whether it is a group of an intp that is gone: its name ends in "_<pid>". */
static bool is_stale(const char *name)
{
	static const char prefix[] = RDT_GROUP_PREFIX "_";
	const size_t len = sizeof(prefix) - 1;
	char *end;

	if (strncmp(name, prefix, len) != 0)
		return false;

	long pid = strtol(name + len, &end, 10);

	return *end == '\0' && pid > 0 && pid != (long)getpid() &&
	       kill((pid_t)pid, 0) != 0 && errno == ESRCH;
}

/* The threads that are left in it go back to the control group. */
static int remove_group(const char *ctrl, const char *name)
{
	char dir[RESCTRL_PATH_MAX], buf[RESCTRL_PATH_MAX];

	snprintf(dir, sizeof(dir), "%s/%s/mon_groups/%.32s", RESCTRL_ROOT, ctrl,
		 name);
	return rmdir(procutil_path(dir, buf, sizeof(buf)));
}

/* Remove what crashed runs left in every control group. Returns how many RMIDs
 * are in use then, one for each control group and one for each monitoring
 * group, or -1. */
static int resctrl_reap_stale(void)
{
	struct ctrl_list l = {0};
	int used = control_groups(&l) == 0 ? l.n : -1;

	for (int i = 0; used >= 0 && i < l.n; i++) {
		char groups[RESCTRL_PATH_MAX];
		struct dirent *e;

		in_ctrl(groups, l.v[i], "mon_groups");

		DIR *d = procutil_opendir(groups);

		while (d && (e = readdir(d)) != NULL) {
			if (strcmp(e->d_name, ".") == 0 ||
			    strcmp(e->d_name, "..") == 0)
				continue;
			if (!is_stale(e->d_name) ||
			    remove_group(l.v[i], e->d_name) != 0)
				used++;
		}
		if (d)
			closedir(d);
	}
	free(l.v);
	return used;
}

/* Whether one more group stays within 75 % of num_rmids. */
static int resctrl_rmid_budget_ok(void)
{
	int max = resctrl_max_rmids();
	int used = resctrl_reap_stale();

	/* Unknown budget (no info dir / no mon_groups dir): do not
	 * block — the subsequent mkdir simply fails if the kernel is
	 * actually out of RMIDs. */
	if (max <= 0 || used < 0)
		return 1;
	return (used + 1) * 4 <= max * 3; /* used+1 ≤ 75 % of max */
}

/* ---- the groups of the target (mbw + llcocc) --------------------------- */

/* Make the group of intp in a control group, unless there is one. */
static int add_group(const char *ctrl)
{
	char dir[RESCTRL_PATH_MAX], buf[RESCTRL_PATH_MAX];

	for (int i = 0; i < g_tgt.ctrl.n; i++)
		if (strcmp(g_tgt.ctrl.v[i], ctrl) == 0)
			return 0;
	if (!resctrl_rmid_budget_ok()) {
		errno = ENOSPC;
		return -1;
	}
	in_group(dir, ctrl, "");
	if (mkdir(procutil_path(dir, buf, sizeof(buf)), 0755) != 0)
		return -1;
	if (ctrl_add(&g_tgt.ctrl, ctrl) != 0) {
		(void)remove_group(ctrl, g_tgt.name);
		return -1;
	}
	return 0;
}

static void remove_groups(void)
{
	for (int i = 0; !g_tgt.host && i < g_tgt.ctrl.n; i++)
		(void)remove_group(g_tgt.ctrl.v[i], g_tgt.name);
	free(g_tgt.ctrl.v);
	g_tgt.ctrl = (struct ctrl_list){0};
	free(g_tgt.last.v);
	g_tgt.last = (struct pid_list){0};
}

/* Put threads of one control group in the group that intp has in it. Returns
 * how many joined, or -1 with errno when one that is there cannot. */
static int join(const char *ctrl, const pid_t *tids, size_t n)
{
	char tasks[RESCTRL_PATH_MAX];
	int joined = 0, refused = 0;

	if (add_group(ctrl) != 0)
		return -1;
	in_group(tasks, ctrl, "tasks");
	for (size_t i = 0; i < n; i++) {
		int rc = write_task(tasks, tids[i]);

		if (rc < 0)
			refused = errno;
		else
			joined += rc;
	}
	if (refused)
		errno = refused;
	return refused ? -1 : joined;
}

/* The same for threads of any control group. The one of a thread is that whose
 * tasks have it, and the default one for all the others. */
static int enrol(pid_t *tids, size_t n)
{
	struct ctrl_list l = {0};
	pid_t *others = malloc((n + 1) * sizeof(*others));
	int joined = 0, refused = 0;

	if (!others || control_groups(&l) != 0) {
		free(others);
		free(l.v);
		return -1;
	}
	for (int i = 0; i < l.n && n > 0; i++) {
		size_t rest = 0, mine = n;

		if (i < l.n - 1) {
			char tasks[RESCTRL_PATH_MAX];
			pid_t *in;

			in_ctrl(tasks, l.v[i], "tasks");

			int n_in = procutil_read_all_ids(tasks, &in);

			if (n_in <= 0)
				continue;
			rest = procutil_ids_missing(in, (size_t)n_in, tids, n,
						    others, n);
			mine = procutil_ids_missing(others, rest, tids, n, tids,
						    n);
			free(in);
		}

		int rc = mine ? join(l.v[i], tids, mine) : 0;

		if (rc < 0)
			refused = errno;
		else
			joined += rc;
		memcpy(tids, others, rest * sizeof(*tids));
		n = rest;
	}
	free(others);
	free(l.v);
	if (refused)
		errno = refused;
	return refused ? -1 : joined;
}

/* The threads of a group that are not in the cgroup any more, as a login
 * session that sshd started, go back to its control group, and to no other:
 * that would take their allocation away. Leaves them in `have`, and returns
 * how many they are. */
static size_t give_back(const char *ctrl, pid_t *have, size_t n, pid_t *want,
			size_t n_want)
{
	char tasks[RESCTRL_PATH_MAX];
	pid_t *now;

	n = procutil_ids_missing(want, n_want, have, n, have, n);
	if (n == 0)
		return 0;

	/* One that started after the cgroup was listed is not in that list. */
	int n_now = procutil_read_all_cgroup_threads(g_tgt.cgroup_path, &now);

	if (n_now < 0)
		return 0;
	n = procutil_ids_missing(now, (size_t)n_now, have, n, have, n);
	free(now);
	in_ctrl(tasks, ctrl, "tasks");
	for (size_t i = 0; i < n; i++)
		write_task(tasks, have[i]);
	return n;
}

/* Give back what is not in the cgroup, and list what the groups hold then. */
static int read_groups(struct pid_list *in, pid_t *want, size_t n_want)
{
	for (int i = 0; i < g_tgt.ctrl.n;) {
		char tasks[RESCTRL_PATH_MAX];
		pid_t *have;

		in_group(tasks, g_tgt.ctrl.v[i], "tasks");

		int n = procutil_read_all_ids(tasks, &have);

		if (n < 0 && errno == ENOENT) {
			/* It went away with its control group. The threads
			 * are in the default one now. */
			g_tgt.ctrl.n--;
			memmove(g_tgt.ctrl.v + i, g_tgt.ctrl.v + i + 1,
				(size_t)(g_tgt.ctrl.n - i) *
					sizeof(*g_tgt.ctrl.v));
			continue;
		}
		if (n < 0 || pid_list_append(in, have, (size_t)n) != 0) {
			free(have);
			return -1;
		}
		if (g_tgt.cgroup_path) {
			size_t out = give_back(g_tgt.ctrl.v[i], have, (size_t)n,
					       want, n_want);

			in->n = procutil_ids_missing(have, out, in->v, in->n,
						     in->v, in->n);
		}
		free(have);
		i++;
	}
	return 0;
}

static unsigned long long ticks_since_boot(void)
{
	unsigned long long hz = (unsigned long long)sysconf(_SC_CLK_TCK);
	struct timespec ts;

	clock_gettime(CLOCK_BOOTTIME, &ts);
	return (unsigned long long)ts.tv_sec * hz +
	       (unsigned long long)ts.tv_nsec / (1000000000ull / hz);
}

/* Whether a thread runs and has done so since `at`, by field 22 of its stat.
 * If not, it has ended, and its ID may be that of another one. */
static bool runs_since(pid_t tid, unsigned long long at)
{
	char path[64], buf[1024];

	snprintf(path, sizeof(path), "/proc/%d/stat", (int)tid);

	const char *p = procutil_read_file(path, buf, sizeof(buf)) > 0
				? strrchr(buf, ')')
				: NULL;

	/* From the space before the state, which is field 3. */
	for (int field = 2; p && field < 22; field++)
		p = strchr(p + 1, ' ');
	return p && strtoull(p, NULL, 10) <= at;
}

/* The threads of a process target are in the groups by inheritance, also those
 * whose parent has ended. One that was there and still runs, but not in them,
 * was moved by someone: list its process, and what that has started since. */
static int moved_threads(const struct pid_list *in, pid_t **out)
{
	pid_t *left = malloc((g_tgt.last.n + 1) * sizeof(*left));
	struct pid_list procs = {0};
	int rc = left ? 0 : -1;
	size_t n =
		rc == 0 ? procutil_ids_missing(in->v, in->n, g_tgt.last.v,
					       g_tgt.last.n, left, g_tgt.last.n)
			: 0;

	*out = NULL;
	for (size_t i = 0; rc == 0 && i < n; i++) {
		pid_t pid = runs_since(left[i], g_tgt.last_at)
				    ? procutil_read_tgid(left[i])
				    : 0;

		if (pid > 0)
			rc = pid_list_add(&procs, pid);
	}
	if (rc == 0 && procs.n > 0)
		rc = target_threads(procs.v, procs.n, NULL, out);
	free(procs.v);
	free(left);
	return rc;
}

/* Say once why resctrl does not count a thread of the target. */
static void tell(int err)
{
	static bool told;

	if (!told)
		fprintf(stderr,
			"intp: a thread of the target cannot join a resctrl "
			"monitoring group (%s); mbw and llcocc %s\n",
			strerror(err),
			g_tgt.refcount > 0 ? "are unavailable until it can"
					   : "do not use resctrl");
	told = true;
}

/* Make the groups hold the threads of the target and, for a cgroup, no others.
 * A task forked inside a group inherits its RMID, but one that enters the
 * cgroup from outside (an exec into a container, a shell that writes
 * cgroup.procs) does not, and mbm_total_bytes and llc_occupancy miss it until
 * it is written. Writes only the TIDs that changed. Returns how many joined,
 * or -1 with errno when one that is there cannot. *moved: whether one of them
 * was in the groups the last time. */
static int sync_groups(bool *moved)
{
	bool start = g_tgt.refcount == 0;
	struct pid_list in = {0};
	pid_t *want = NULL, *news = NULL;
	int n = 0, rc = -1;

	/* Listed before the groups: what these threads start in between is in
	 * them, and not one that is missing. */
	if (start || g_tgt.cgroup_path)
		n = target_threads(g_tgt.pids, g_tgt.n_pids, g_tgt.cgroup_path,
				   &want);
	if (n < 0 || read_groups(&in, want, (size_t)n) != 0)
		goto out;
	if (!start && !g_tgt.cgroup_path)
		n = moved_threads(&in, &want);
	if (n < 0)
		goto out;

	size_t left = procutil_ids_missing(in.v, in.n, want, (size_t)n, want,
					   (size_t)n);

	news = malloc((left + 1) * sizeof(*news));
	if (!news || pid_list_append(&in, want, left) != 0)
		goto out;
	*moved = procutil_ids_missing(g_tgt.last.v, g_tgt.last.n, want, left,
				      news, left) < left;
	rc = left > 0 ? enrol(want, left) : 0;
	/* An empty cgroup has a group too: it counts 0. */
	if (rc == 0 && g_tgt.ctrl.n == 0)
		rc = add_group(".");
	if (rc < 0 && !start)
		tell(errno);
	free(g_tgt.last.v);
	g_tgt.last = in;
	g_tgt.last_at = ticks_since_boot();
	in = (struct pid_list){0};
out:
	free(in.v);
	free(want);
	free(news);
	return rc;
}

#define SYNC_TRIES 10

int resctrl_target_group_acquire(const pid_t *pids, size_t n_pids,
				 const char *cgroup_path)
{
	int joined, tries = 0;
	bool moved;

	if (g_tgt.refcount > 0) {
		/* Reuse the groups that the first backend already created so
		 * mbw and llcocc read the same RMIDs instead of stealing the
		 * target's tasks from each other. */
		g_tgt.refcount++;
		return 0;
	}
	if (resctrl_ensure_mounted() != 0)
		return -1;

	g_tgt.host = n_pids == 0 && !cgroup_path;
	g_tgt.pids = pids;
	g_tgt.n_pids = n_pids;
	g_tgt.cgroup_path = cgroup_path;
	g_tgt.left_out = false;
	if (g_tgt.host) {
		g_tgt.refcount = 1;
		return 0;
	}

	/* A thread can start others before it is in a group, and these are not
	 * in one: until there is none left. */
	snprintf(g_tgt.name, sizeof(g_tgt.name), "%s_%d", RDT_GROUP_PREFIX,
		 (int)getpid());
	do
		joined = sync_groups(&moved);
	while (joined > 0 && ++tries < SYNC_TRIES);
	if (joined > 0 && cgroup_path)
		joined = 0; /* they keep entering it: each sample adds them */
	if (joined != 0) {
		int err = joined < 0 ? errno : EAGAIN;

		remove_groups();
		tell(err);
		errno = err;
		return -1;
	}
	g_tgt.refcount = 1;
	return 0;
}

int resctrl_target_group_rescan(const struct resctrl_event *ev)
{
	static bool told;
	bool was_out = g_tgt.left_out, moved = false;

	if (g_tgt.refcount <= 0 || g_tgt.host)
		return 0;
	g_tgt.left_out = sync_groups(&moved) < 0;
	if (was_out || g_tgt.left_out || moved)
		g_tgt.gaps++;
	if (moved && !g_tgt.left_out && !told)
		fprintf(stderr,
			"intp: a thread of the target was taken out of its "
			"resctrl monitoring group; it is back, and mbw and "
			"llcocc have no value for that time\n");
	told |= moved;
	return ev->gaps == g_tgt.gaps ? 0 : -1;
}

void resctrl_target_group_release(void)
{
	if (g_tgt.refcount > 0 && --g_tgt.refcount == 0)
		remove_groups();
}
