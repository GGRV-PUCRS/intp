/* SPDX-License-Identifier: MIT */
/*
 * test_probe — intp_probe_ebpf() names the right reason.
 *
 * The outcome depends on who runs the test: root with CAP_BPF gets OK,
 * anyone else NOT_PERMITTED. What must not happen on a kernel that has
 * BPF kprobe programs is KERNEL_TOO_OLD: libbpf's feature probe answers
 * "unsupported" for a load refused with EPERM, and the probe used to
 * pass that on as an old kernel.
 */

#include <intp/intp.h>
#include <intp/version.h>

#include "intp_test.h"

#if INTP_HAVE_EBPF
#include <sys/syscall.h>
#include <sys/utsname.h>

#include <errno.h>
#include <stdio.h>
#include <unistd.h>

/* 1 when the running kernel is at least major.minor. */
static int kernel_at_least(int major, int minor)
{
	struct utsname u;
	int a = 0, b = 0;

	if (uname(&u) != 0 || sscanf(u.release, "%d.%d", &a, &b) != 2)
		return 0;
	return a > major || (a == major && b >= minor);
}

/* 0 where bpf(2) does not exist, whatever the kernel version says: under
 * qemu-user, for example, when the package is built for another
 * architecture. KERNEL_TOO_OLD is the right answer there. */
static int has_bpf_syscall(void)
{
	return syscall(SYS_bpf, -1, NULL, 0) != -1 || errno != ENOSYS;
}
#endif

int main(void)
{
	INTP_TEST_BEGIN("probe");

	enum intp_probe_result r = intp_probe_ebpf();

#if INTP_HAVE_EBPF
	INTP_EXPECT(r != INTP_PROBE_UNSUPPORTED);
	if (kernel_at_least(5, 8) && has_bpf_syscall())
		INTP_EXPECT(r != INTP_PROBE_KERNEL_TOO_OLD);
#else
	INTP_EXPECT_EQ(r, INTP_PROBE_UNSUPPORTED);
#endif

	return INTP_TEST_END();
}
