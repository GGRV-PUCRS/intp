/* SPDX-License-Identifier: MIT */
/*
 * test_registry.c — backend registry mechanics: linker-section
 * collection, priority ordering, operator disables, probe-driven
 * selection, init fall-through, unavailable marking.
 *
 * The fake backends below register into the same "intp_backends"
 * section as the real in-tree ones (this binary links the internal
 * static archive with link_whole, so both sets are visible). The
 * fakes back the "netp" metric, which has no real backend in the
 * Phase-1 tree; cpu has the real procfs chain.
 */

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include "../../src/core/core.h"
#include "intp_test.h"

static int fake_hi_probe_rc;
static int fake_hi_init_rc;
static int fake_hi_errno;

static int fake_hi_probe(void)
{
	errno = EINVAL; /* what a probe leaves says nothing of the init */
	return fake_hi_probe_rc;
}

static int fake_hi_init(void)
{
	if (fake_hi_errno)
		errno = fake_hi_errno;
	return fake_hi_init_rc;
}

static int fake_hi_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	out->value = 42.0;
	out->status = INTP_CORE_OK;
	out->backend_id = "fake_hi";
	out->note = NULL;
	return 0;
}

static void cleanup_noop(void)
{
}

static const struct intp_core_backend fake_hi = {
	.metric = "netp",
	.id = "fake_hi",
	.description = "test backend, high priority",
	.model = "test",
	.scope = "system",
	.requires = "fake_hi probe must pass",
	.priority = INTP_PRIORITY_HIGHEST,
	.probe = fake_hi_probe,
	.init = fake_hi_init,
	.read = fake_hi_read,
	.cleanup = cleanup_noop,
};

static int probe_ok(void)
{
	return 0;
}

static int init_ok(void)
{
	return 0;
}

static int fake_lo_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	out->value = 7.0;
	out->status = INTP_CORE_DEGRADED;
	out->backend_id = "fake_lo";
	out->note = NULL;
	return 0;
}

/* HIGH outranks every real in-tree pure-C backend (MEDIUM and below),
 * so fall-through from fake_hi lands here deterministically regardless
 * of which real backends probe successfully on the host. */
static const struct intp_core_backend fake_lo = {
	.metric = "netp",
	.id = "fake_lo",
	.description = "test backend, below fake_hi but above the real ones",
	.model = "test",
	.scope = "system",
	.requires = "always available",
	.priority = INTP_PRIORITY_HIGH,
	.probe = probe_ok,
	.init = init_ok,
	.read = fake_lo_read,
	.cleanup = cleanup_noop,
};

/* eBPF-lineage fake (ADR-0013): sorts before fake_hi (same priority,
 * lower chain_order). Its probe fails by default so the selection tests
 * above it are unaffected; the engine/defer tests switch it on. */
static int fake_ebpf_probe_rc = -1;
static const char *fake_ebpf_defer_reason;

static int fake_ebpf_probe(void)
{
	return fake_ebpf_probe_rc;
}

static const char *fake_ebpf_defer(void)
{
	return fake_ebpf_defer_reason;
}

static const struct intp_core_backend fake_ebpf = {
	.metric = "netp",
	.id = "fake_ebpf",
	.description = "test backend, eBPF lineage",
	.model = "test",
	.scope = "system",
	.requires = "fake_ebpf probe must pass",
	.priority = INTP_PRIORITY_HIGHEST,
	.chain_order = -1,
	.lineage = INTP_LINEAGE_EBPF,
	.defer = fake_ebpf_defer,
	.probe = fake_ebpf_probe,
	.init = init_ok,
	.read = fake_lo_read,
	.cleanup = cleanup_noop,
};

INTP_BACKEND_REGISTER(fake_hi);
INTP_BACKEND_REGISTER(fake_lo);
INTP_BACKEND_REGISTER(fake_ebpf);

/* The eBPF backends register at INTP_PRIORITY_HIGH and, on a root + BTF
 * host, their probe passes and they win selection: ebpf_bytes sorts
 * before fake_lo on the id tie-break (both HIGH), ebpf_sched outranks
 * the MEDIUM/LOW procfs cpu chain, and ebpf_softirq gives nets a value.
 * That would mask the pure-C / fake-backend selection mechanics this
 * test pins down, so every open disables them. An id that matches no
 * registered backend (a -Dwith_ebpf=disabled build) is a harmless
 * no-op; the eBPF backends carry their own coverage in the live suite. */
#define EBPF_OFF_IDS "ebpf_bytes", "ebpf_softirq", "ebpf_svctm", "ebpf_sched"

static const char *ebpf_off[] = {EBPF_OFF_IDS, NULL};
static const struct intp_options OPTS_EBPF_OFF = {
	.disabled_backends = ebpf_off,
};

static struct intp_core_selection *find_sel(struct intp_ctx *ctx,
					    const char *metric)
{
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		if (strcmp(ctx->sel[m].metric, metric) == 0)
			return &ctx->sel[m];
	}
	return NULL;
}

/* Why `metric` does not use the backend `id`: "" when it does, or when no
 * reason is recorded. */
static const char *reason(struct intp_ctx *ctx, const char *metric,
			  const char *id)
{
	const struct intp_core_selection *sel = find_sel(ctx, metric);

	for (int i = 0; i < sel->n_candidates; i++)
		if (strcmp(sel->candidates[i]->id, id) == 0)
			return sel->rejected[i] ? sel->rejected[i] : "";
	return "no such backend";
}

/* --force-backend: the reasons follow it, and a backend that cannot start,
 * or that the operator disabled, leaves the selection as it was. */
static void test_force(void)
{
	static const char *const cpu_off[] = {"cpu", NULL};
	struct intp_core_force force = {"netp", "fake_lo"};
	struct intp_core_extras ex = {.forces = &force, .n_forces = 1};
	struct intp_ctx *ctx = NULL;

	fake_ebpf_probe_rc = 0;
	INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &ex, &ctx), 0);
	INTP_EXPECT_STREQ(find_sel(ctx, "netp")->active->id, "fake_lo");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_lo"), "");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_ebpf"),
			  "another backend was forced");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_hi"),
			  "another backend was forced");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "ebpf_bytes"),
			  INTP_HAVE_EBPF ? "disabled by operator"
					 : "no such backend");
	intp_close(ctx);

	/* The one after the forced backend is not better than the selected. */
	force.backend_id = "fake_hi";
	fake_hi_init_rc = -1;
	INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &ex, &ctx), 0);
	INTP_EXPECT_STREQ(find_sel(ctx, "netp")->active->id, "fake_ebpf");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_ebpf"), "");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_hi"), "init failed");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_lo"),
			  "lower priority than the selected backend");
	intp_close(ctx);
	fake_hi_init_rc = 0;

	fake_hi_probe_rc = -1;
	INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &ex, &ctx), 0);
	INTP_EXPECT_STREQ(find_sel(ctx, "netp")->active->id, "fake_ebpf");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_hi"),
			  "fake_hi probe must pass");
	intp_close(ctx);
	fake_hi_probe_rc = 0;
	fake_ebpf_probe_rc = -1;

	force = (struct intp_core_force){"cpu", "procfs_system"};
	ex.disabled_metrics = cpu_off;
	INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &ex, &ctx), 0);
	INTP_EXPECT(find_sel(ctx, "cpu")->active == NULL);
	intp_close(ctx);
	ex.disabled_metrics = NULL;

	const char *off[] = {"fake_hi", EBPF_OFF_IDS, NULL};
	struct intp_options opts = {.disabled_backends = off};

	force = (struct intp_core_force){"netp", "fake_hi"};
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), 0);
	INTP_EXPECT_STREQ(find_sel(ctx, "netp")->active->id, "fake_lo");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_hi"),
			  "disabled by operator");
	intp_close(ctx);
}

/* The portable metrics can be measured alone. */
static void test_no_core_metric(void)
{
	static const char *const off[] = {"netp",  "nets",   "blk", "mbw",
					  "llcmr", "llcocc", "cpu", NULL};
	struct intp_options opts = {.experimental = true, .interval_ms = 1};
	struct intp_core_extras ex = {.disabled_metrics = off,
				      .portable_metrics = true};
	struct intp_ctx *ctx = NULL;
	struct intp_sample s;

	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), 0);
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
	intp_close(ctx);

	ex.portable_metrics = false;
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), 0);
	INTP_EXPECT_EQ(intp_sample(ctx, &s), -ENODEV);
	intp_close(ctx);
}

int main(void)
{
	INTP_TEST_BEGIN("core/registry");

	/* --- selection prefers the higher-priority passing backend --- */
	fake_hi_probe_rc = 0;
	fake_hi_init_rc = 0;

	struct intp_ctx *ctx = NULL;

	INTP_EXPECT_EQ(intp_open(&OPTS_EBPF_OFF, &ctx), 0);
	INTP_EXPECT_NOT_NULL(ctx);

	struct intp_core_selection *netp = find_sel(ctx, "netp");

	INTP_EXPECT_NOT_NULL(netp);
	INTP_EXPECT_NOT_NULL(netp->active);
	INTP_EXPECT_STREQ(netp->active->id, "fake_hi");
	INTP_EXPECT(netp->n_candidates >= 2);

	struct intp_core_selection *cpu = find_sel(ctx, "cpu");

	INTP_EXPECT_NOT_NULL(cpu->active);
	INTP_EXPECT_STREQ(cpu->active->id, "procfs_system");

	/* Disabling every backend of a metric marks it unavailable. */
	{
		const char *all_nets_off[] = {
			"nets:procfs_softirq",
			"nets:procfs_throughput",
			EBPF_OFF_IDS,
			NULL,
		};
		struct intp_options opts_off = {
			.disabled_backends = all_nets_off,
		};
		struct intp_ctx *ctx_off = NULL;

		intp_close(ctx);
		INTP_EXPECT_EQ(intp_open(&opts_off, &ctx_off), 0);

		struct intp_core_selection *nets = find_sel(ctx_off, "nets");

		INTP_EXPECT(nets->active == NULL);
		INTP_EXPECT_STREQ(reason(ctx_off, "nets", "procfs_softirq"),
				  "disabled by operator");
		INTP_EXPECT_STREQ(reason(ctx_off, "nets", "procfs_throughput"),
				  "disabled by operator");
		intp_close(ctx_off);
		INTP_EXPECT_EQ(intp_open(&OPTS_EBPF_OFF, &ctx), 0);
	}

	/* Second concurrent open is refused (singleton target state). */
	struct intp_ctx *ctx2 = NULL;

	INTP_EXPECT_EQ(intp_open(NULL, &ctx2), -EBUSY);

	intp_close(ctx);

	/* --- probe failure falls through to the next candidate --- */
	fake_hi_probe_rc = -1;
	INTP_EXPECT_EQ(intp_open(&OPTS_EBPF_OFF, &ctx), 0);
	netp = find_sel(ctx, "netp");
	INTP_EXPECT_NOT_NULL(netp->active);
	INTP_EXPECT_STREQ(netp->active->id, "fake_lo");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_hi"),
			  "fake_hi probe must pass");
	intp_close(ctx);

	/* --- init failure falls through (probe ok, init fails) --- */
	fake_hi_probe_rc = 0;
	fake_hi_init_rc = -1;
	INTP_EXPECT_EQ(intp_open(&OPTS_EBPF_OFF, &ctx), 0);
	netp = find_sel(ctx, "netp");
	INTP_EXPECT_NOT_NULL(netp->active);
	INTP_EXPECT_STREQ(netp->active->id, "fake_lo");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_hi"), "init failed");
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_lo"), "");
	intp_close(ctx);

	/* --- and the reason has what the init left in errno --- */
	fake_hi_errno = EACCES;
	INTP_EXPECT_EQ(intp_open(&OPTS_EBPF_OFF, &ctx), 0);
	INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_hi"),
			  "init failed: Permission denied");
	intp_close(ctx);
	fake_hi_errno = 0;
	fake_hi_init_rc = 0;

	/* --- operator disable skips a backend (bare id form) --- */
	const char *disabled[] = {"fake_hi", EBPF_OFF_IDS, NULL};
	struct intp_options opts = {
		.disabled_backends = disabled,
	};

	INTP_EXPECT_EQ(intp_open(&opts, &ctx), 0);
	netp = find_sel(ctx, "netp");
	INTP_EXPECT_STREQ(netp->active->id, "fake_lo");
	intp_close(ctx);

	/* --- metric:id disable form --- */
	const char *disabled2[] = {"netp:fake_hi", EBPF_OFF_IDS, NULL};
	struct intp_options opts2 = {
		.disabled_backends = disabled2,
	};

	INTP_EXPECT_EQ(intp_open(&opts2, &ctx), 0);
	netp = find_sel(ctx, "netp");
	INTP_EXPECT_STREQ(netp->active->id, "fake_lo");
	intp_close(ctx);

	/* --- engines and defer (ADR-0013) --- */
	{
		static const struct intp_core_force force_ebpf = {
			.metric = "netp",
			.backend_id = "fake_ebpf",
		};
		struct intp_core_extras ex = {0};

		fake_ebpf_probe_rc = 0;

		/* AUTO: the passing eBPF-lineage fake wins. */
		INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &ex, &ctx), 0);
		netp = find_sel(ctx, "netp");
		INTP_EXPECT_STREQ(netp->active->id, "fake_ebpf");
		intp_close(ctx);

		/* AUTO + defer: it steps aside, with the reason recorded. */
		fake_ebpf_defer_reason = "test defer";
		INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &ex, &ctx), 0);
		netp = find_sel(ctx, "netp");
		INTP_EXPECT_STREQ(netp->active->id, "fake_hi");
		INTP_EXPECT_STREQ(reason(ctx, "netp", "fake_ebpf"),
				  "test defer");
		intp_close(ctx);

		/* EBPF engine ignores defer and drops stable-only backends:
		 * cpu's real chain is stable-only once ebpf_sched is off. */
		ex.engine = INTP_ENGINE_EBPF;
		INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &ex, &ctx), 0);
		netp = find_sel(ctx, "netp");
		INTP_EXPECT_STREQ(netp->active->id, "fake_ebpf");
		cpu = find_sel(ctx, "cpu");
		INTP_EXPECT(cpu->active == NULL);
		intp_close(ctx);
		fake_ebpf_defer_reason = NULL;

		/* STABLE engine excludes the eBPF lineage... */
		ex.engine = INTP_ENGINE_STABLE;
		INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &ex, &ctx), 0);
		netp = find_sel(ctx, "netp");
		INTP_EXPECT_STREQ(netp->active->id, "fake_hi");
		cpu = find_sel(ctx, "cpu");
		INTP_EXPECT_STREQ(cpu->active->id, "procfs_system");
		intp_close(ctx);

		/* ...but an operator force overrides the engine. */
		ex.forces = &force_ebpf;
		ex.n_forces = 1;
		INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &ex, &ctx), 0);
		netp = find_sel(ctx, "netp");
		INTP_EXPECT_STREQ(netp->active->id, "fake_ebpf");
		intp_close(ctx);

		/* An unknown engine value is rejected. */
		struct intp_core_extras bad = {.engine = 99};

		INTP_EXPECT_EQ(intp_core_open_ex(&OPTS_EBPF_OFF, &bad, &ctx),
			       -EINVAL);
		fake_ebpf_probe_rc = -1;
	}

	test_force();
	test_no_core_metric();

	return INTP_TEST_END();
}
