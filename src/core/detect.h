/* SPDX-License-Identifier: MIT */
/*
 * detect.h — hardware and environment capability detection for V2.
 *
 * Ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/include/detect.h @ 2e87b30fc762
 *
 * Detection is read-only (cpuinfo, sysfs, /proc, optional dmidecode).
 * It never modifies kernel state. Results are cached in
 * system_capabilities_t so backends and main can share a single
 * detection pass.
 */

#ifndef INTP_DETECT_H
#define INTP_DETECT_H

#include <stdbool.h>
#include <stdio.h>

typedef enum {
	VENDOR_INTEL,
	VENDOR_AMD,
	VENDOR_ARM,
	VENDOR_UNKNOWN
} cpu_vendor_t;

typedef enum { ENV_BAREMETAL, ENV_CONTAINER, ENV_VM, ENV_UNKNOWN } exec_env_t;

/* CPU and topology */
cpu_vendor_t detect_cpu_vendor(void);
const char *detect_cpu_model(void);
int detect_num_sockets(void);
/* The same from a given /sys/devices/system/cpu; 0 when it has none. */
int detect_count_sockets(const char *cpu_dir);
int detect_num_cores(void);

/* RDT / resctrl capabilities */
int detect_rdt_cmt(void);	    /* Intel Cache Monitoring Technology */
int detect_rdt_mbm(void);	    /* Memory Bandwidth Monitoring */
int detect_amd_qos(void);	    /* AMD Platform QoS (Rome+) */
int detect_arm_mpam(void);	    /* ARM MPAM (kernel 6.19+) */
int detect_resctrl_mounted(void);   /* /sys/fs/resctrl mounted */
int detect_resctrl_mountable(void); /* can mount it ourselves */

/* perf_event_open capabilities */
int detect_perf_available(void);
int detect_perf_paranoid_level(void); /* -1..4, or 4 if unreadable */
int detect_perf_uncore_imc(void);
/* The data fabric of Zen to Zen 3, whose events for the memory channels are
 * those of perfev_open_amd_df(). Zen 4 and later have other events. */
int detect_perf_amd_df(void);
int detect_amd_zen1_3(const char *cpuinfo); /* text of /proc/cpuinfo */
int detect_perf_arm_cmn(void);

/* Kernel and environment */
int detect_kernel_version(int *major, int *minor);
bool detect_kernel_before(int major, int minor);
/* Whether blk has to go by the time of the requests: Linux 5.0 to 5.17 counts a
 * clock tick as busy time of a disk when a request starts, and the rest when it
 * ends. Linux 5.18 to 6.9 can do so as well, which its version does not tell. */
bool detect_disk_time_late(void);
/* Linux before 5.0 looks at each start and end of a request whether the disk
 * has any, for which some versions look at the wrong ones. */
bool detect_disk_time_old(void);
/* Whether the kernel can stop the counters of the memory controllers, and not
 * only their times, while the CPU that reads them changes from one cgroup to
 * another. Linux 6.2 to 6.6.1 does if any program counts a cgroup. Also true
 * before 6.2, which stops neither. */
bool detect_cgroup_stops_uncore(void);
bool detect_nohz_full(void); /* CPUs without a clock tick while one task runs */
bool detect_nohz_off(void);  /* a clock tick on idle CPUs, too */
exec_env_t detect_execution_environment(void);
int detect_pmu_passthrough(void);

/* Hardware constants (rate-limit normalization) */
long detect_nic_speed_bps(const char *iface); /* -1 if unknown */
/* Capacity of every last-level cache of the host: one per socket on Intel
 * Xeon, one per core complex on AMD EPYC. 0 if unknown. */
long detect_llc_size_bytes(void);
long detect_count_llc_bytes(const char *cpu_dir);
/* Peak DRAM bandwidth of the populated channels of every socket. */
long detect_memory_bandwidth_max_bps(void);
/* How the ceiling above was derived, e.g. "4 memory channels (dmidecode:
 * 4 DIMMs) x 4400 MT/s (dmidecode) x 8 B". Static storage; never NULL. */
const char *detect_memory_bandwidth_source(void);
/* 1 when a factor is a guess (nothing tells the channels, or which DIMMs share
 * one, or the speed): mbw percentages are then not absolute. */
int detect_memory_bandwidth_is_fallback(void);
/* Pieces of the ceiling, exposed for the unit tests. */
int detect_mbw_imc_boxes(const char *devices_dir); /* uncore_imc_<N> */
int detect_mbw_edac_channels(const char *mc_dir);  /* 0 if unusable */
struct detect_mbw_found {
	int edac, dimms, boxes; /* what the three functions give, or 0 */
	int named; /* channels in the names of the DIMMs; 0: not in all */
	int sockets;
	long speed_mt; /* 0: unknown */
};
/* From the output of dmidecode: the DIMMs, their channels and their speed. */
void detect_mbw_parse_dmi(const char *text, struct detect_mbw_found *f);
/* The populated channels of all sockets, in how[] where the number is from, and
 * in *fallback whether it is a guess. cpuinfo: the text of /proc/cpuinfo. */
int detect_mbw_channels(const struct detect_mbw_found *f, const char *cpuinfo,
			char *how, size_t len, int *fallback);
/* The ceiling of such a host, which the two functions above describe then. */
long detect_mbw_ceiling(const struct detect_mbw_found *f, const char *cpuinfo);
/* netp denominator interface: the default route first, then a physical
 * interface that is up (see detect.c). Static storage; never NULL. */
const char *detect_default_iface(void);
/* Whether the network namespace of intp is not the first one, that of the host,
 * as in a container. */
bool detect_own_netns(void);
/* The interfaces in the network namespace of intp. */
struct detect_ifaces {
	bool foreign;	/* /sys has those of another one, as after nsenter -n */
	bool several;	/* the same traffic can pass more than one of them */
	char main[64];	/* the network card of the default route, or what leads
			 * out of a container, or "" when that is not known */
	char other[64]; /* one whose traffic passes others too, as that of a
			 * bridge or a tunnel does, or "" */
};
void detect_ifaces_here(struct detect_ifaces *found);
/* Find the network card[64] that the traffic of iface passes, or "": that of a
 * VLAN, or the first port in use of a bridge that is one. The interface that
 * several cards are bonded to stands for them. */
void detect_card_below(const char *iface, char *card);
/* The interface of the IPv4 default route in a table like /proc/net/route, or
 * -1 when it has none. */
int detect_route_iface(const char *route_path, char *out, size_t out_sz);
int detect_default_disk(char *out, size_t out_sz);
/* The path of a file of a disk in /sys/class/block, where the slash that a
 * disk name can have (etherd/e0.0) is a '!'. Returns -1 when it is too
 * long. */
int detect_disk_path(char *out, size_t size, const char *disk,
		     const char *file);
long detect_disk_max_bps(const char *disk); /* class estimate (bytes/s);
					     * -1 unknown */

typedef struct {
	cpu_vendor_t vendor;
	char cpu_model[128];
	int num_sockets;
	int num_cores;

	int has_rdt_cmt;
	int has_rdt_mbm;
	int has_amd_qos;
	int has_arm_mpam;
	int resctrl_usable;

	int perf_usable;
	int perf_paranoid;
	int perf_uncore_imc;
	int perf_amd_df;
	int perf_arm_cmn;

	exec_env_t env;
	int pmu_passthrough; /* only meaningful if env == ENV_VM */

	int kernel_major;
	int kernel_minor;

	long nic_speed_bps; /* -1 if unknown */
	long llc_size_bytes;
	long mem_bw_max_bps;
	char default_iface[64];
	char default_disk[64];
} system_capabilities_t;

void detect_all(system_capabilities_t *caps);
void print_capabilities(const system_capabilities_t *caps, FILE *out);

/* Cached after first detect_all() so backends can read without
 * re-detecting. */
const system_capabilities_t *detect_cached(void);

#endif /* INTP_DETECT_H */
