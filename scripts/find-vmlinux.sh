#!/bin/sh
# SPDX-License-Identifier: MIT
#
# find-vmlinux.sh — print the vmlinux.h the BPF objects compile against.
#
# meson runs it at configure time with the value of -Dvmlinux_h:
#   auto  the distribution's header, else the checked-in dump, so the
#         result does not depend on the kernel the build host runs;
#   host  the running kernel's BTF (prints "host"; meson dumps it);
#   PATH  that file (a relative one starts at the source root).
# CO-RE relocations make any of them load-time portable.
#
# A candidate must hold the types the BPF programs need: Debian's
# linux-bpf-dev is only an #error on architectures whose kernel has no
# BTF. In a cross build the headers of the build machine's kernel
# packages describe the wrong architecture, so they are not considered.
#
# usage: find-vmlinux.sh CHOICE CHECKED_IN IS_CROSS CLANG CC...

set -eu

choice="$1"
checked_in="$2"
is_cross="$3"
clang="$4"
shift 4

usable() {
	[ -r "$1" ] && "$clang" -target bpf -w -fms-extensions \
		-fsyntax-only -x c \
		-include "$1" - 2>/dev/null <<-'EOF'
		int task[sizeof(struct task_struct)];
		int blkg[sizeof(((struct bio *)0)->bi_blkg)];
	EOF
}

# One path per line, preferred first: Debian and Ubuntu (linux-bpf-dev,
# found through the C compiler's own search path), then the newest
# header of Fedora (kernel-devel), Arch (linux-headers) and Alpine
# (linux-*-dev).
distribution_headers() {
	echo '#include <linux/bpf/vmlinux.h>' | "$@" -M -x c - 2>/dev/null |
		tr ' ' '\n' | grep '/linux/bpf/vmlinux\.h$' || true
	[ "$is_cross" = true ] || for h in \
		/usr/src/kernels/*/vmlinux.h \
		/usr/lib/modules/*/build/vmlinux.h \
		/usr/src/linux-headers-*/vmlinux.h; do
		[ ! -r "$h" ] || echo "$h"
	done | sort -rV
}

case "$choice" in
host)
	[ -r /sys/kernel/btf/vmlinux ] || {
		echo "vmlinux_h=host, but this kernel has no /sys/kernel/btf/vmlinux" >&2
		exit 1
	}
	echo host
	;;
auto)
	for h in $(distribution_headers "$@") "$checked_in"; do
		if usable "$h"; then
			echo "$h"
			exit 0
		fi
	done
	echo "no usable vmlinux.h for this architecture: install the" \
		"distribution's header or set -Dvmlinux_h (docs/BUILDING.md)" >&2
	exit 1
	;;
*)
	case "$choice" in
	/*) ;;
	*) choice="$PWD/$choice" ;;
	esac
	usable "$choice" || {
		echo "vmlinux_h=$choice is missing or lacks the kernel types intp needs" >&2
		exit 1
	}
	echo "$choice"
	;;
esac
