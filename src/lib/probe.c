/* SPDX-License-Identifier: MIT */
/*
 * probe.c — runtime capability probes.
 *
 * These probes report whether the kernel and the calling process can
 * exercise a given backend without loading any persistent BPF program
 * or attaching anywhere. They exist so packagers, install tests, and
 * monitoring agents can answer "will intp work on this host?" before
 * the sampling loop is committed.
 */

#include <intp/intp.h>
#include <intp/version.h>

#include <errno.h>

#if INTP_HAVE_EBPF
#include <linux/bpf.h>

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <unistd.h>

/* Load a two-instruction kprobe program ("return 0") and close it at
 * once. Returns 0 when the kernel accepts it, else the errno of the
 * load. */
static int kprobe_load_errno(void)
{
	const struct bpf_insn insns[] = {
		{.code = BPF_ALU64 | BPF_MOV | BPF_K, .dst_reg = BPF_REG_0},
		{.code = BPF_JMP | BPF_EXIT},
	};
	int fd;

	errno = 0;
	fd = bpf_prog_load(BPF_PROG_TYPE_KPROBE, NULL, "GPL", insns,
			   sizeof(insns) / sizeof(insns[0]), NULL);
	if (fd >= 0) {
		close(fd);
		return 0;
	}
	return errno ? errno : -fd;
}
#endif

__attribute__((visibility("default"))) enum intp_probe_result
intp_probe_ebpf(void)
{
#if INTP_HAVE_EBPF
	int rc, err;

	/* Silence libbpf's stderr chatter; the caller translates the
	 * result code into user-facing text. */
	libbpf_set_print(NULL);

	/* KPROBE is the lowest-common-denominator BPF program type. The
	 * full per-metric backend list probes its own type in Stage 2. */
	rc = libbpf_probe_bpf_prog_type(BPF_PROG_TYPE_KPROBE, NULL);
	if (rc > 0)
		return INTP_PROBE_OK;
	if (rc == -EPERM || rc == -EACCES)
		return INTP_PROBE_NOT_PERMITTED;
	if (rc < 0) {
		errno = -rc;
		return INTP_PROBE_ERROR;
	}

	/* rc == 0 means only that libbpf's test load failed. It answers 0
	 * for a kernel without the program type and for a caller that may
	 * not load programs alike, so an unprivileged caller on a current
	 * kernel was told that the kernel is too old. Repeat the load and
	 * read its errno: the kernel checks the caller's capabilities
	 * before it looks at the program type. */
	err = kprobe_load_errno();
	switch (err) {
	case 0:
		return INTP_PROBE_OK;
	case EPERM:
	case EACCES:
		return INTP_PROBE_NOT_PERMITTED;
	case EINVAL:
	case ENOSYS:
		return INTP_PROBE_KERNEL_TOO_OLD;
	default:
		errno = err;
		return INTP_PROBE_ERROR;
	}
#else
	return INTP_PROBE_UNSUPPORTED;
#endif
}
