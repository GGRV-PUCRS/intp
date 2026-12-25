/* SPDX-License-Identifier: MIT */
/*
 * intp(1) — Linux interference profiler CLI.
 *
 * A thin wrapper over libintp. A linked program can do most of it through
 * <intp/intp.h>. The options that are not in the public API yet, such as PID
 * lists, the engine and the portable metrics, are in struct intp_core_extras
 * (src/core/core.h). Sampling flow:
 *
 *   parse args → intp_open (backend probe + selection) →
 *   sink->open → intp_sample loop → sink->close → intp_close
 *
 * On SIGINT/SIGTERM the sampling loop exits cleanly and backend
 * cleanup releases any held resources (perf fds, resctrl mon_groups).
 */

#include <intp/intp.h>

#include <sys/resource.h>

#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <net/if.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../backends/common/procutil.h"
#include "../core/core.h"
#include "../core/detect.h"
#include "../output/output.h"
#include "../plugins/portable-metrics/portable.h"
#include "serve_uri.h"
#if INTP_HAVE_OTEL
#include "otlp.h"
#endif

static const char usage_text[] =
	"Usage: intp [OPTIONS]\n"
	"\n"
	"Linux interference profiler — measures cross-workload interference\n"
	"across CPU, last-level cache, memory bandwidth, block I/O, and\n"
	"network resources. Produces structured samples on stdout.\n"
	"\n"
	"Targeting:\n"
	"  -p, --pid PID              profile a specific process\n"
	"      --pids LIST            profile a comma-separated PID list\n"
	"      --comm NAME            profile the processes that have this "
	"comm\n"
	"                             name when intp starts\n"
	"  -c, --cgroup PATH          profile a cgroup-v2 path\n"
	"      --target-container P   alias of --cgroup (container tenant)\n"
	"      --target-vm IFACE      (experimental) profile a KVM/QEMU VM "
	"via its\n"
	"                             host tap iface; combine with -c "
	"QEMU_SCOPE\n"
	"      --tap-iface NAME       with --target-vm, another tap iface for "
	"netp\n"
	"      --exact                leaf-only cgroup matching in the BPF "
	"programs\n"
	"      --cpu-norm MODE        cpu divisor: online (default, all "
	"online CPUs)\n"
	"                             or cgroup (CPUs the cgroup may use: "
	"cpuset\n"
	"                             capped by cpu.max)\n"
	"      (default: profile the whole system)\n"
	"\n"
	"Experimental (require --experimental; ADR-0008):\n"
	"      --experimental         opt in to experimental features\n"
	"      --portable-metrics     (experimental) append the "
	"system.portable.*\n"
	"                             metric set (schedlat psi_mem membw_est "
	"psi_io\n"
	"                             schedthr steal psp idle_preempt)\n"
	"\n"
	"Sampling:\n"
	"  -i, --interval DURATION    sampling interval (default: 1s; e.g. "
	"100ms)\n"
	"  -d, --duration DURATION    stop after DURATION (default: run "
	"forever)\n"
	"\n"
	"Output:\n"
	"  -f, --format FORMAT        jsonl (default), tsv-legacy-v1, "
	"prometheus,\n"
	"                             otlp (OTLP/HTTP+JSON; built with "
	"-Dwith_otel)\n"
	"      --print-schema         describe the metrics and their backends "
	"in\n"
	"                             JSON, then exit\n"
	"      --serve[=URI]          long-running exposition mode (Prometheus "
	"on\n"
	"                             127.0.0.1:9100)\n"
	"                             URI examples: prometheus  "
	"prometheus://:10067\n"
	"                             (note: must use --serve=URI, not --serve "
	"URI)\n"
	"\n"
	"Diagnostics:\n"
	"      --probe                check whether eBPF backends will work "
	"here\n"
	"      --list-backends        print capabilities and per-metric "
	"backend\n"
	"                             candidates, then exit\n"
	"\n"
	"Backend control:\n"
	"      --engine ENGINE        auto (default: eBPF where it works, "
	"stable ABI\n"
	"                             otherwise), stable (only the C "
	"backends,\n"
	"                             across-intp v2.1; alias c) or ebpf "
	"(only the\n"
	"                             eBPF lineage, across-intp v3.3; alias "
	"v3.3)\n"
	"      --disable-backend NAME force a backend off (NAME or "
	"metric:NAME)\n"
	"      --force-backend M:ID   force a backend, e.g. mbw:resctrl_mbm "
	"or\n"
	"                             schedlat:ebpf_schedlat (repeatable; "
	"overrides\n"
	"                             --engine for that metric)\n"
	"      --disable-metric M     skip metric M entirely\n"
	"\n"
	"Hardware overrides (0/absent = autodetect):\n"
	"      --nic-speed-bps N      link capacity for netp, in bytes/s\n"
	"      --mem-bw-max-bps N     max DRAM bandwidth for mbw, in "
	"bytes/s\n"
	"      --llc-size-bytes N     LLC capacity of all sockets, for llcocc\n"
	"      --disk-bw-max-bps N    device ceiling for cgroup blk, in "
	"bytes/s\n"
	"      --iface NAME           network interface\n"
	"      --disk NAME            block device\n"
	"\n"
	"Plugins:\n"
	"      --plugin-dir DIR       additional plugin search directory\n"
	"      --enable-plugin NAME   load only the named plugins "
	"(comma-separated)\n"
	"      --disable-plugin NAME  do not load the named plugins "
	"(comma-separated)\n"
	"\n"
	"Misc:\n"
	"  -v, --verbose              increase logging level\n"
	"  -V, --version              print version and build options, then "
	"exit\n"
	"  -h, --help                 print this help and exit\n"
	"\n"
	"For documentation see intp(1) or "
	"https://github.com/GGRV-PUCRS/intp.\n";

static void print_version(void)
{
	printf("intp %s\n", intp_version_string());
	printf("Build options:\n");
#if INTP_HAVE_EBPF
	printf("  eBPF backends:        enabled\n");
#else
	printf("  eBPF backends:        disabled\n");
#endif
#if INTP_HAVE_BPFTRACE
	printf("  bpftrace plugin:      enabled\n");
#endif
#if INTP_HAVE_GPU_NVML
	printf("  GPU NVML plugin:      enabled\n");
#endif
#if INTP_HAVE_GPU_ROCM
	printf("  GPU ROCm plugin:      enabled\n");
#endif
#if INTP_HAVE_GPU_ZES
	printf("  GPU Level Zero plug.: enabled\n");
#endif
#if INTP_HAVE_PROMETHEUS
	printf("  Prometheus sink:      enabled\n");
#else
	printf("  Prometheus sink:      disabled\n");
#endif
#if INTP_HAVE_OTEL
	printf("  OpenTelemetry sink:   enabled\n");
#endif
	printf("\n");
	printf("intp is the production successor to across-intp "
	       "(https://github.com/GGRV-PUCRS/across-intp).\n");
	printf("License: MIT. See LICENSE in the source distribution.\n");
}

static void print_help(void)
{
	fputs(usage_text, stdout);
}

/* The counters take several descriptors per CPU, or per thread of a
 * process target. The usual soft limit of 1024 is too low for a host with
 * a few hundred CPUs or a server with as many threads. */
static void raise_fd_limit(void)
{
	struct rlimit rl;

	if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < rl.rlim_max) {
		rl.rlim_cur = rl.rlim_max;
		(void)setrlimit(RLIMIT_NOFILE, &rl);
	}
}

static volatile sig_atomic_t g_running = 1;

static void on_signal(int sig)
{
	(void)sig;
	g_running = 0;
}

/* Parse "1", "1.5", "2s", "100ms" into milliseconds; <0 on error. */
static long parse_duration_ms(const char *s)
{
	char *end;
	double v = strtod(s, &end);

	if (end == s || !(v >= 0 && v < 1e12)) /* also "nan" and "inf" */
		return -1;
	if (*end == '\0' || strcmp(end, "s") == 0)
		return (long)(v * 1000.0);
	if (strcmp(end, "ms") == 0)
		return (long)v;
	return -1;
}

enum {
	OPT_PRINT_SCHEMA = 1000,
	OPT_PLUGIN_DIR,
	OPT_ENABLE_PLUGIN,
	OPT_DISABLE_PLUGIN,
	OPT_DISABLE_BACKEND,
	OPT_SERVE,
	OPT_PROBE,
	OPT_LIST_BACKENDS,
	OPT_FORCE_BACKEND,
	OPT_DISABLE_METRIC,
	OPT_NIC_SPEED,
	OPT_MEM_BW,
	OPT_LLC_SIZE,
	OPT_DISK_BW,
	OPT_IFACE,
	OPT_DISK,
	OPT_PIDS,
	OPT_COMM,
	OPT_TARGET_CONTAINER,
	OPT_TARGET_VM,
	OPT_TAP_IFACE,
	OPT_EXACT,
	OPT_EXPERIMENTAL,
	OPT_PORTABLE,
	OPT_ENGINE,
	OPT_CPU_NORM,
};

static const struct option long_opts[] = {
	{"pid", required_argument, NULL, 'p'},
	{"cgroup", required_argument, NULL, 'c'},
	{"interval", required_argument, NULL, 'i'},
	{"duration", required_argument, NULL, 'd'},
	{"format", required_argument, NULL, 'f'},
	{"verbose", no_argument, NULL, 'v'},
	{"version", no_argument, NULL, 'V'},
	{"help", no_argument, NULL, 'h'},
	{"print-schema", no_argument, NULL, OPT_PRINT_SCHEMA},
	{"plugin-dir", required_argument, NULL, OPT_PLUGIN_DIR},
	{"enable-plugin", required_argument, NULL, OPT_ENABLE_PLUGIN},
	{"disable-plugin", required_argument, NULL, OPT_DISABLE_PLUGIN},
	{"disable-backend", required_argument, NULL, OPT_DISABLE_BACKEND},
	{"serve", optional_argument, NULL, OPT_SERVE},
	{"probe", no_argument, NULL, OPT_PROBE},
	{"list-backends", no_argument, NULL, OPT_LIST_BACKENDS},
	{"force-backend", required_argument, NULL, OPT_FORCE_BACKEND},
	{"disable-metric", required_argument, NULL, OPT_DISABLE_METRIC},
	{"nic-speed-bps", required_argument, NULL, OPT_NIC_SPEED},
	{"mem-bw-max-bps", required_argument, NULL, OPT_MEM_BW},
	{"llc-size-bytes", required_argument, NULL, OPT_LLC_SIZE},
	{"disk-bw-max-bps", required_argument, NULL, OPT_DISK_BW},
	{"iface", required_argument, NULL, OPT_IFACE},
	{"disk", required_argument, NULL, OPT_DISK},
	{"pids", required_argument, NULL, OPT_PIDS},
	{"comm", required_argument, NULL, OPT_COMM},
	{"target-container", required_argument, NULL, OPT_TARGET_CONTAINER},
	{"target-vm", required_argument, NULL, OPT_TARGET_VM},
	{"tap-iface", required_argument, NULL, OPT_TAP_IFACE},
	{"exact", no_argument, NULL, OPT_EXACT},
	{"experimental", no_argument, NULL, OPT_EXPERIMENTAL},
	{"portable-metrics", no_argument, NULL, OPT_PORTABLE},
	{"engine", required_argument, NULL, OPT_ENGINE},
	{"cpu-norm", required_argument, NULL, OPT_CPU_NORM},
	{NULL, 0, NULL, 0},
};

/* --engine NAME -> enum intp_core_engine. "c"/"v2.1" and "v3.3" name the
 * across-intp variant each engine reproduces. */
static int parse_engine(const char *s, int *out)
{
	if (strcmp(s, "auto") == 0)
		*out = INTP_ENGINE_AUTO;
	else if (strcmp(s, "stable") == 0 || strcmp(s, "c") == 0 ||
		 strcmp(s, "v2.1") == 0)
		*out = INTP_ENGINE_STABLE;
	else if (strcmp(s, "ebpf") == 0 || strcmp(s, "v3.3") == 0)
		*out = INTP_ENGINE_EBPF;
	else
		return -1;
	return 0;
}

/* Split "metric:backend_id", the argument of --force-backend, in place
 * (ported parse_force from across-intp intp-hybrid.c @ 2e87b30fc762). */
static int parse_force(char *spec, struct intp_core_force *out)
{
	char *colon = strchr(spec, ':');

	if (!colon || colon == spec || !colon[1])
		return -1;
	*colon = '\0';
	out->metric = spec;
	out->backend_id = colon + 1;
	return 0;
}

/* Port of the v2.1 --list-backends report: capability dump, selected
 * backend per metric, then the full ordered candidate list. */
static const char *lineage_tag(unsigned int lineage)
{
	if ((lineage & INTP_LINEAGE_STABLE) && (lineage & INTP_LINEAGE_EBPF))
		return "both";
	if (lineage & INTP_LINEAGE_EBPF)
		return "ebpf";
	return "stable";
}

static int run_list_backends(struct intp_ctx *ctx)
{
	print_capabilities(detect_cached(), stdout);
	printf("\n# selected backends:\n");
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		const struct intp_core_selection *sel = &ctx->sel[m];
		const char *bid = sel->active ? sel->active->id : "none";
		const char *desc = sel->active	   ? sel->active->description
				   : sel->disabled ? "disabled by operator"
						   : "no backend probed "
						     "successfully";

		printf("  %-7s %-22s %s\n", sel->metric, bid, desc);
	}
	printf("\n# backend candidates (ordered by priority):\n");
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		const struct intp_core_selection *sel = &ctx->sel[m];

		printf("%s:\n", sel->metric);
		for (int j = 0; j < sel->n_candidates; j++) {
			const struct intp_core_backend *b = sel->candidates[j];
			const char *mark = (sel->active == b) ? "*" : " ";

			printf("  %s %-22s %-6s %s\n", mark, b->id,
			       lineage_tag(b->lineage),
			       b->description ? b->description : "");
			if (sel->rejected[j])
				printf("      %-22s rejected: %s\n", "",
				       sel->rejected[j]);
		}
	}
	if (ctx->portable_enabled) {
		printf("\n# system.portable.* candidates (chain order):\n");
		for (size_t i = 0; i < intp_portable_count(); i++) {
			const char *active = intp_portable_backend(i);
			const char *id, *desc;
			unsigned int lin;

			printf("%s:\n", intp_portable_name(i) + 16);
			for (size_t j = 0;
			     intp_portable_candidate(i, j, &id, &desc, &lin) ==
			     0;
			     j++)
				printf("  %s %-22s %-6s %s\n",
				       (active && strcmp(active, id) == 0)
					       ? "*"
					       : " ",
				       id, lineage_tag(lin), desc ? desc : "");
		}
	}
	printf("\n# engine: %s  (lineage: stable = across-intp v2.1, ebpf = "
	       "v3.3, both = shared)\n",
	       intp_core_engine_name(intp_core_engine_get()));
	return intp_output_flush(stdout) == 0 ? 0 : -errno;
}

/* Run intp_probe_ebpf() and write a one-line human-readable status.
 * Exit code semantics let scripts branch on the failure mode:
 *   0  ok                      eBPF will work
 *   2  kernel too old          host needs an upgrade
 *   3  not permitted           process needs CAP_BPF / CAP_SYS_ADMIN
 *   4  unsupported             libintp built without eBPF
 *   5  error                   probe itself failed (see errno) */
static int run_probe_ebpf(void)
{
	enum intp_probe_result r = intp_probe_ebpf();
	switch (r) {
	case INTP_PROBE_OK:
		printf("intp probe: eBPF backends OK\n");
		return 0;
	case INTP_PROBE_KERNEL_TOO_OLD:
		printf("intp probe: eBPF UNAVAILABLE — kernel lacks BPF "
		       "program support (need 5.8+)\n");
		return 2;
	case INTP_PROBE_NOT_PERMITTED:
		printf("intp probe: eBPF UNAVAILABLE — caller lacks CAP_BPF or "
		       "CAP_SYS_ADMIN\n");
		return 3;
	case INTP_PROBE_UNSUPPORTED:
		printf("intp probe: eBPF UNAVAILABLE — this build was compiled "
		       "without libbpf\n");
		return 4;
	case INTP_PROBE_ERROR:
	default:
		printf("intp probe: eBPF UNKNOWN — probe failed (errno %d: "
		       "%s)\n",
		       errno, strerror(errno));
		return 5;
	}
}

/* A hardware override: a plain number, 0 for detection. atol() read "10G"
 * as 10 and turned every value into the maximum. */
static int parse_override(const char *opt, const char *s, long *out)
{
	char *end;

	errno = 0;
	*out = strtol(s, &end, 10);
	if (end != s && *end == '\0' && *out >= 0 && errno == 0)
		return 0;
	fprintf(stderr, "intp: bad %s: %s (expected a number, no suffix)\n",
		opt, s);
	return -1;
}

static bool have_disk(const char *name)
{
	char path[PATH_MAX];

	if (!*name || *name == '.' || strchr(name, '!'))
		return false;
	return detect_disk_path(path, sizeof(path), name, "") == 0 &&
	       access(path, F_OK) == 0;
}

/* The kernel's name of a block device given as "sda", "/dev/sda" or a link
 * such as /dev/mapper/vg-lv. NULL when there is no such device. */
static const char *disk_name(const char *arg)
{
	static char real[PATH_MAX];

	if (strncmp(arg, "/dev/", 5) != 0)
		return have_disk(arg) ? arg : NULL;
	if (!realpath(arg, real) || strncmp(real, "/dev/", 5) != 0)
		return NULL;
	if (have_disk(real + 5))
		return real + 5;
	arg = strrchr(real, '/') + 1; /* /dev/block/sda */
	return have_disk(arg) ? arg : NULL;
}

/* intp_open() refuses a target that does not exist; say which one. */
static void print_open_error(const struct intp_options *o, int rc)
{
	if (rc == -ESRCH && o->target.kind == INTP_TARGET_PID)
		fprintf(stderr, "intp: no such process: %d\n",
			(int)o->target.pid);
	else if (rc == -ESRCH)
		fprintf(stderr, "intp: no process left to measure\n");
	else if (rc == -EACCES)
		fprintf(stderr, "intp: /proc hides a target process from "
				"this user\n");
	else if (rc == -EREMOTE)
		fprintf(stderr, "intp: /proc is that of another PID namespace, "
				"where the same IDs are other processes: use "
				"unshare(1) with --mount-proc, and nsenter(1) "
				"with both -m and -p\n");
	else if (rc == -ENOENT)
		fprintf(stderr, "intp: no such cgroup: %s\n",
			o->target.cgroup_path);
	else if (rc == -ESTALE)
		fprintf(stderr,
			"intp: the cgroup is created again all the time: %s\n",
			o->target.cgroup_path);
	else if (rc == -ENODEV)
		fprintf(stderr, "intp: no such network interface: %s\n",
			o->target.tap_iface);
	else
		fprintf(stderr, "intp: open failed: %s\n", intp_strerror(rc));
}

static void print_no_metric(void)
{
	fprintf(stderr, "intp: no metric can be measured: --list-backends says "
			"why\n");
}

static void print_write_error(int err)
{
	fprintf(stderr, "intp: cannot write the output: %s\n", strerror(err));
}

#define MAX_NAMES 64

/* A list that has n names takes at most MAX_NAMES. */
static void expect_room(size_t n, const char *name)
{
	if (n < MAX_NAMES)
		return;
	fprintf(stderr, "intp: more than %d names: %s\n", MAX_NAMES, name);
	exit(2);
}

/* Append a name to a list that NULL ends. */
static void add_name(const char **list, const char *name)
{
	size_t n = 0;

	while (list[n])
		n++;
	expect_room(n, name);
	list[n] = name;
}

/* The same for each name of a comma-separated list (e.g. --enable-plugin
 * a,b). The copy of the option is never freed, so the list is static: else a
 * leak sanitizer reports the copy when main() returns. */
static void add_names(const char **list, const char *option)
{
	char *save = NULL, *copy = strdup(option);
	char *name = copy ? strtok_r(copy, ",", &save) : NULL;

	if (!name) {
		fprintf(stderr, "intp: expected the name of a plugin\n");
		exit(2);
	}
	for (; name; name = strtok_r(NULL, ",", &save))
		add_name(list, name);
}

static void announce_server(const struct intp_ctx *ctx, const char *host,
			    uint16_t port)
{
	fprintf(stderr,
		"intp: serving Prometheus exposition on %s:%u (live values, "
		"%ums cadence).\n"
		"intp: scrape http://%s:%u/metrics ; SIGINT to stop.\n",
		host, port, ctx->opts.interval_ms, host, port);
}

static int run_sampling(const struct intp_options *opts,
			const struct intp_core_extras *extras,
			const char *format, long duration_ms,
			bool print_schema_only, bool list_backends,
			bool do_serve,
			const struct intp_serve_target *serve_tgt)
{
	struct intp_ctx *ctx = NULL;
	raise_fd_limit();

	int rc = intp_core_open_ex(opts, extras, &ctx);

	if (rc) {
		print_open_error(opts, rc);
		return 1;
	}

	if (list_backends || print_schema_only) {
		rc = list_backends ? run_list_backends(ctx)
				   : intp_print_schema(ctx, STDOUT_FILENO);
		intp_close(ctx);
		if (rc)
			print_write_error(-rc);
		return rc ? 1 : 0;
	}

	if (do_serve) {
		struct intp_serve_opts so = {
			.bind_host = serve_tgt->host,
			.port = serve_tgt->port,
			.ready = announce_server,
		};

		intp_core_print_caveats(stderr, ctx);
		rc = intp_core_serve_prometheus_ex(ctx, &so);
		intp_close(ctx);
		if (rc == -ENOSYS) {
			fprintf(stderr,
				"intp: --serve prometheus unavailable: built "
				"with -Dwith_prometheus=false.\n");
			return 4;
		}
		if (rc == -ENODEV) {
			print_no_metric();
			return 1;
		}
		if (rc < 0) {
			fprintf(stderr, "intp: cannot serve on %s:%u: %s\n",
				serve_tgt->host[0] ? serve_tgt->host
						   : "127.0.0.1",
				serve_tgt->port, strerror(-rc));
			return 1;
		}
		return 0;
	}

	const struct intp_output_vtable *sink = NULL;
#if INTP_HAVE_OTEL
	if (strcmp(format, "otlp") == 0)
		sink = &intp_output_otlp;
#endif
	if (!sink)
		sink = intp_output_find(format);

	if (!sink) {
		fprintf(stderr,
			"intp: unknown or not-yet-built format '%s'."
			" Available:",
			format);
		const struct intp_output_vtable *const *it = intp_output_list();
		for (; *it; it++)
			fprintf(stderr, " %s", (*it)->format_name);
#if INTP_HAVE_OTEL
		fprintf(stderr, " %s", intp_output_otlp.format_name);
#endif
		fprintf(stderr, "\n");
		intp_close(ctx);
		return 2;
	}

	if (sink->open && sink->open(NULL, STDOUT_FILENO) != 0) {
		fprintf(stderr, "intp: failed to open output sink\n");
		intp_close(ctx);
		return 1;
	}

	intp_core_print_caveats(stderr, ctx);

	struct sigaction sigact = {.sa_handler = on_signal};

	sigemptyset(&sigact.sa_mask);
	sigaction(SIGINT, &sigact, NULL);
	sigaction(SIGTERM, &sigact, NULL);

	struct timespec start;

	clock_gettime(CLOCK_MONOTONIC, &start);

	int exit_code = 0;

	while (g_running) {
		struct intp_sample s;

		rc = intp_sample(ctx, &s);
		if (rc == -EINTR)
			break;
		if (rc) {
			if (rc == -ENODEV)
				print_no_metric();
			else
				fprintf(stderr, "intp: sampling failed: %s\n",
					intp_strerror(rc));
			exit_code = 1;
			break;
		}
		if (sink->emit && sink->emit(NULL, &s) != 0) {
			print_write_error(errno);
			exit_code = 1;
			break;
		}

		if (duration_ms > 0) {
			struct timespec now;

			clock_gettime(CLOCK_MONOTONIC, &now);
			long elapsed_ms =
				(long)(now.tv_sec - start.tv_sec) * 1000L +
				(now.tv_nsec - start.tv_nsec) / 1000000L;
			if (elapsed_ms >= duration_ms)
				break;
		}
	}

	if (sink->close)
		sink->close(NULL);
	intp_close(ctx);
	return exit_code;
}

int main(int argc, char *argv[])
{
	struct intp_options opts = {
		.target = {.kind = INTP_TARGET_SYSTEM},
		.interval_ms = 1000,
	};
	const char *format = "jsonl";
	long duration_ms = 0; /* 0 = run forever */
	bool do_print_schema = false;
	bool do_list_backends = false;
	bool do_serve = false;
	struct intp_serve_target serve_tgt = {.port = 9100};
	const char *disabled_backends[MAX_NAMES + 1] = {NULL};
	const char *disabled_metrics[MAX_NAMES + 1] = {NULL};
	const char *plugin_dirs[MAX_NAMES + 1] = {NULL};
	static const char *enabled_plugins[MAX_NAMES + 1];
	static const char *disabled_plugins[MAX_NAMES + 1];
	struct intp_core_force forces[MAX_NAMES];
	struct intp_core_extras extras = {0};
	static pid_t pid_list[INTP_CORE_MAX_PIDS + 1]; /* 1 more: too many */
	const char *cgroup_arg = NULL;		       /* --cgroup */
	const char *tap_arg = NULL;		       /* --tap-iface */
	const char *vm_arg = NULL;		       /* --target-vm */
	pid_t pid_arg = 0;			       /* --pid */
	bool want_portable = false; /* --portable-metrics given */
	int opt;

	while ((opt = getopt_long(argc, argv, "p:c:i:d:f:vVh", long_opts,
				  NULL)) != -1) {
		switch (opt) {
		case 'V':
			print_version();
			return 0;
		case 'h':
			print_help();
			return 0;
		case OPT_PRINT_SCHEMA:
			do_print_schema = true;
			break;
		case OPT_PROBE:
			return run_probe_ebpf();
		case OPT_SERVE:
			if (intp_parse_serve_uri(optarg, &serve_tgt) != 0)
				return 2;
			do_serve = true;
			break;
		case 'p': {
			char *pend = NULL;
			long pid = strtol(optarg, &pend, 10);

			if (pend == optarg || *pend != '\0' || pid <= 0 ||
			    pid > INT_MAX) {
				fprintf(stderr, "intp: bad --pid: %s\n",
					optarg);
				return 2;
			}
			opts.target.kind = INTP_TARGET_PID;
			opts.target.pid = pid_arg = (pid_t)pid;
			break;
		}
		case 'c':
		case OPT_TARGET_CONTAINER:
			opts.target.kind = INTP_TARGET_CGROUP;
			opts.target.cgroup_path = optarg;
			cgroup_arg = optarg;
			break;
		case OPT_PIDS:
			extras.n_pids =
				intp_parse_pid_list(optarg, pid_list,
						    INTP_CORE_MAX_PIDS + 1);
			if (extras.n_pids <= 0) {
				fprintf(stderr, "intp: bad --pids list: %s\n",
					optarg);
				return 2;
			}
			extras.pids = pid_list;
			break;
		case OPT_COMM:
			extras.n_pids =
				intp_find_pids_by_comm(optarg, pid_list,
						       INTP_CORE_MAX_PIDS + 1);
			if (extras.n_pids == 0) {
				fprintf(stderr,
					"intp: no process has the comm name "
					"'%s'%s\n",
					optarg,
					strlen(optarg) > 15
						? " (the kernel keeps 15 "
						  "characters of it)"
						: "");
				return 1;
			}
			extras.pids = pid_list;
			break;
		case OPT_TARGET_VM:
			/* VM netp comes from the host-side tap iface; the
			 * other metrics, except nets, are scoped by a
			 * separate -c <qemu scope> passed alongside (the
			 * union then carries cgroup_path while kind stays
			 * VM). */
			vm_arg = optarg;
			break;
		case OPT_TAP_IFACE:
			tap_arg = optarg;
			break;
		case OPT_EXACT:
			extras.exact = 1;
			break;
		case OPT_EXPERIMENTAL:
			opts.experimental = true;
			break;
		case OPT_PORTABLE:
			want_portable = true;
			break;
		case OPT_ENGINE:
			if (parse_engine(optarg, &extras.engine) != 0) {
				fprintf(stderr,
					"intp: bad --engine: %s (expected "
					"auto, "
					"stable or ebpf)\n",
					optarg);
				return 2;
			}
			break;
		case OPT_CPU_NORM:
			if (strcmp(optarg, "cgroup") == 0) {
				extras.cpu_norm_cgroup = 1;
			} else if (strcmp(optarg, "online") == 0) {
				extras.cpu_norm_cgroup = 0;
			} else {
				fprintf(stderr,
					"intp: --cpu-norm: expected 'online' "
					"or 'cgroup', got '%s'\n",
					optarg);
				return 2;
			}
			break;
		case 'i': {
			long ms = parse_duration_ms(optarg);

			if (ms <= 0 || (unsigned long)ms > UINT32_MAX) {
				fprintf(stderr, "intp: bad --interval: %s\n",
					optarg);
				return 2;
			}
			opts.interval_ms = (uint32_t)ms;
			break;
		}
		case 'd':
			duration_ms = parse_duration_ms(optarg);
			if (duration_ms <= 0) {
				fprintf(stderr, "intp: bad --duration: %s\n",
					optarg);
				return 2;
			}
			break;
		case 'f':
			format = optarg;
			break;
		case 'v':
			opts.log_level++;
			break;
		case OPT_DISABLE_BACKEND:
			add_name(disabled_backends, optarg);
			break;
		case OPT_LIST_BACKENDS:
			do_list_backends = true;
			break;
		case OPT_FORCE_BACKEND:
			expect_room(extras.n_forces, optarg);
			if (parse_force(optarg, &forces[extras.n_forces]) !=
			    0) {
				fprintf(stderr,
					"intp: bad --force-backend spec: %s\n",
					optarg);
				return 2;
			}
			extras.n_forces++;
			break;
		case OPT_DISABLE_METRIC:
			add_name(disabled_metrics, optarg);
			break;
		case OPT_NIC_SPEED:
			if (parse_override("--nic-speed-bps", optarg,
					   &extras.nic_speed_bps_override))
				return 2;
			break;
		case OPT_MEM_BW:
			if (parse_override("--mem-bw-max-bps", optarg,
					   &extras.mem_bw_max_bps_override))
				return 2;
			break;
		case OPT_LLC_SIZE:
			if (parse_override("--llc-size-bytes", optarg,
					   &extras.llc_size_bytes_override))
				return 2;
			break;
		case OPT_DISK_BW:
			if (parse_override("--disk-bw-max-bps", optarg,
					   &extras.disk_bw_max_bps_override))
				return 2;
			break;
		case OPT_IFACE: {
			static char iface[IF_NAMESIZE];

			if (procutil_iface_name(optarg, iface) != 0) {
				fprintf(stderr,
					"intp: no such network interface: "
					"%s\n",
					optarg);
				return 1;
			}
			extras.iface = iface;
			break;
		}
		case OPT_DISK:
			extras.disk = disk_name(optarg);
			if (!extras.disk) {
				fprintf(stderr,
					"intp: no such block device: %s\n",
					optarg);
				return 1;
			}
			break;
		case OPT_PLUGIN_DIR:
			if (!*optarg) {
				fprintf(stderr, "intp: expected the name of a "
						"directory\n");
				return 2;
			}
			add_name(plugin_dirs, optarg);
			break;
		case OPT_ENABLE_PLUGIN:
			add_names(enabled_plugins, optarg);
			break;
		case OPT_DISABLE_PLUGIN:
			add_names(disabled_plugins, optarg);
			break;
		default:
			fprintf(stderr, "Try 'intp --help' for usage.\n");
			return 2;
		}
	}

	if (optind < argc) {
		fprintf(stderr, "intp: unexpected argument: %s\n",
			argv[optind]);
		return 2;
	}
	if (extras.n_pids > INTP_CORE_MAX_PIDS) {
		fprintf(stderr,
			"intp: more than %d processes; put them in a cgroup "
			"and use --cgroup\n",
			INTP_CORE_MAX_PIDS);
		return 2;
	}
	if (tap_arg && !vm_arg) {
		fprintf(stderr, "intp: --tap-iface needs --target-vm\n");
		return 2;
	}
	if (cgroup_arg && (pid_arg || extras.n_pids > 0)) {
		fprintf(stderr, "intp: the target is a cgroup or processes, "
				"not both\n");
		return 2;
	}

	/* --target-vm wins over any -c/-p kind set during parsing: the
	 * union carries the qemu-scope cgroup path (or NULL) while the
	 * kind stays VM (ported v2.1 --target-vm + --cgroup pairing). */
	if (vm_arg) {
		opts.target.kind = INTP_TARGET_VM;
		opts.target.cgroup_path = cgroup_arg;
		opts.target.tap_iface = tap_arg ? tap_arg : vm_arg;
		/* The union has no place left for the process of --pid. */
		if (pid_arg && extras.n_pids == 0) {
			pid_list[0] = pid_arg;
			extras.pids = pid_list;
			extras.n_pids = 1;
		}
	}

	/* Experimental fences (ADR-0008): refuse BEFORE opening, with
	 * the friendly message; intp_core_open_ex enforces -EPERM too. */
	if (vm_arg && !opts.experimental) {
		fprintf(stderr,
			"intp: --target-vm is experimental and requires "
			"--experimental.\n"
			"      VM targeting is unvalidated, pending the "
			"C26/C27 validation campaign\n"
			"      on the RDT testbed. See the \"stability\" "
			"fields in --print-schema for\n"
			"      what is validated today.\n");
		return 2;
	}
	if (want_portable && !opts.experimental) {
		fprintf(stderr,
			"intp: --portable-metrics is experimental and "
			"requires --experimental.\n"
			"      The system.portable.* set is unvalidated, "
			"pending the C26/C27\n"
			"      validation campaign on the RDT testbed. See "
			"the \"stability\" fields\n"
			"      in --print-schema for what is validated "
			"today.\n");
		return 2;
	}
	if (want_portable)
		extras.portable_metrics = 1;

	/* --engine=ebpf reproduces across-intp v3.3: refuse to sample when
	 * eBPF cannot load, instead of producing a run of unavailable
	 * readings. Introspection (--list-backends, --print-schema) still
	 * runs and shows why. */
	if (extras.engine == INTP_ENGINE_EBPF && !do_list_backends &&
	    !do_print_schema && intp_probe_ebpf() != INTP_PROBE_OK) {
		fprintf(stderr,
			"intp: --engine=ebpf needs working eBPF backends; run "
			"'intp --probe' for the reason.\n");
		return 2;
	}

	opts.disabled_backends = disabled_backends;
	extras.disabled_metrics = disabled_metrics;
	opts.plugin_dirs = plugin_dirs;
	opts.disabled_plugins = disabled_plugins;
	extras.enabled_plugins = enabled_plugins;
	extras.forces = forces;

	return run_sampling(&opts, &extras, format, duration_ms,
			    do_print_schema, do_list_backends, do_serve,
			    &serve_tgt);
}
