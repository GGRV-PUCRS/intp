# Writing plugins for `intp`

`intp` ships with a tight set of seven OS-level metrics in its core.
Everything else — GPU counters, database internals, application-level
signals, exotic output formats — lives in plugins. This document is
the contract you need to satisfy to write one.

If you are adding a *new metric* to `intp`, you are almost certainly
writing a plugin. Adding a metric to core requires an ADR and very
strong justification (see [GOVERNANCE.md](../GOVERNANCE.md) and
[CONTRIBUTING.md](../CONTRIBUTING.md)).

---

## The three plugin kinds

| Kind              | When to use it                                                                |
|-------------------|-------------------------------------------------------------------------------|
| `backend`         | You have an alternate way to collect an *existing* core metric on some hosts. |
| `metric_provider` | You are adding *new* metrics — GPU, DB, vector, app, custom.                  |
| `output_sink`     | You are adding an output format we don't ship in tree.                        |

Only `metric_provider` plugins load today. The other two kinds are part of
the interface, but the loader still skips them, with a message under
`-v`.

---

## What a plugin is, mechanically

A plugin is a `.so` (shared object) that:

1. Declares the ABI version it was built against
   (`INTP_PLUGIN_ABI_VERSION`).
2. Exports one data symbol, `intp_plugin_descriptor`, of type
   `struct intp_plugin_descriptor`, which describes the plugin.
3. Implements the small vtable for its kind (init, sample / format,
   shutdown).
4. Optionally exports `intp_plugin_self_test()` so the loader can
   sanity-check the build before registering.

The descriptor includes:

- **Identity**: name, vendor, license SPDX identifier, semantic
  version.
- **Kind**: `backend` / `metric_provider` / `output_sink`.
- **Schema**: an array of `struct intp_metric_schema`, ended by an empty
  entry, with the metrics it publishes (metric_provider only).
- **Capabilities required**: file paths, sysfs nodes, kernel features
  (`CAP_PERFMON`, `CAP_BPF`), minimum kernel version, vendor
  constraints. See [Capability declarations](#capability-declarations)
  for the ones the loader checks.
- **Vtable**: function pointers the registry calls.

The full struct lives in
[`include/intp/plugin.h`](../include/intp/plugin.h).

---

## What a plugin publishes

The name of a metric starts with a namespace of your own, such as
`gpu.nvidia.*` or `app.<service>.*`. Prometheus gets the whole name, with the
unit: `app.hello.tick` is `intp_app_hello_tick_total`. `intp` skips a plugin
that declares a metric

- without a namespace, such as `cpu`;
- in `system.interference.*` or `system.portable.*`, which are those of `intp`;
- that is there already, or that Prometheus takes for another one: it has a `_`
  for each `.` and `-`, so `app.web.p99` and `app.web-p99` of the same unit are
  one, and `psi.mem` in `ratio` is the `system.portable.psi_mem` of `intp` (a
  metric without a unit in the list can have any);
- with a name of more than 127 characters.

`intp` reads the list of the metrics after `init()`, which can fill it. From
then on `sample()` can publish these metrics, in the units of the list, and
nothing else: `intp` leaves the rest out, and says so once. A value that is not
a finite number, such as 0/0, counts as unavailable. When `sample()` fails 8
times in a row, `intp` says so and does not call it again.

---

## Where plugins are looked up

In order:

1. Paths passed via `--plugin-dir <path>` on the command line (most
   specific).
2. The colon-separated paths in `$INTP_PLUGIN_DIR`.
3. `/usr/local/lib/intp/plugins/` — for local builds.
4. `/usr/lib/intp/plugins/` — for distro-packaged plugins.
5. `$XDG_DATA_HOME/intp/plugins/` (defaulting to
   `~/.local/share/intp/plugins/`).

Only files named `intp-plugin-<name>.so` are loaded. The directory must
belong to root, or to you for 1, 2 and 5, and the file to root or to the
owner of the directory. Neither may be writable by everyone, nor, in 3 and
4, by a group.

An `intp` that can have more rights than the user who started it skips 1, 2
and 5, and says so (for 5 only with `-v`). That is one that is setuid or
setgid, one that has file capabilities (`setcap`), and one that a rule of
SELinux (without `noatsecure`) or AppArmor (such as `Px`) moves to another
domain. Its plugins belong in 3.

If two directories have a plugin with the same name, the first one found
is used. Disable a plugin without uninstalling it:
`--disable-plugin=<name>`. Enable only specific plugins:
`--enable-plugin=<name>,<name>`. When no plugin has a name given to one
of these two options, or intp did not load one that it was told to
enable, it says so. `intp -v` says why it refused a plugin (owner or
permissions, ABI, kind, requirements). It does not mention a plugin that
these two options leave out, or a second one with the same name.

A distribution package of a plugin is best named `intp-plugin-<name>`.

---

## ABI stability

- Pre-1.0 (`0.x` releases): the ABI is **unstable**. Breaking changes
  can land in any minor release; we will flag them in
  [`CHANGELOG.md`](../CHANGELOG.md) and bump
  `INTP_PLUGIN_ABI_VERSION`.
- From 1.0 onwards: the ABI freezes. We commit to source-and-binary
  compatibility within a major version. Plugins can declare a *range*
  of supported ABI versions in their descriptor; the loader accepts them
  when the range includes the ABI version of `libintp`.

CI runs `abidiff` against the latest release tag on pull requests that
change the public headers or the library. Before 1.0 it only reports;
from 1.0 on, a breaking change also needs a new major version and an ADR.

---

## Skeleton for a metric_provider plugin

`examples/plugin-hello-world/` is the minimal end-to-end example. Its
shape:

```c
#include <intp/plugin.h>

#include <errno.h>
#include <stdlib.h>

struct hello_state {
        uint64_t tick;
};

static int hello_init(struct intp_plugin_ctx *ctx)
{
        /* Open file handles, set up state. Return 0 on success. */
        struct hello_state *s = calloc(1, sizeof(*s));

        if (!s)
                return -ENOMEM;
        intp_plugin_ctx_set_private(ctx, s);
        return 0;
}

static int hello_sample(struct intp_plugin_ctx *ctx,
                        struct intp_sample_buffer *out)
{
        /* Append your metric values to `out`. */
        struct hello_state *s = intp_plugin_ctx_get_private(ctx);

        return intp_sample_append_u64(out, "app.hello.tick",
                                      INTP_UNIT_COUNT, s->tick++);
}

static void hello_shutdown(struct intp_plugin_ctx *ctx)
{
        /* Free anything you allocated in init. */
        free(intp_plugin_ctx_get_private(ctx));
}

static const struct intp_metric_schema hello_metrics[] = {
        {
                .name = "app.hello.tick",
                .unit = INTP_UNIT_COUNT,
                .description = "Monotonic tick counter (demo).",
        },
        { 0 }
};

INTP_PLUGIN_DEFINE(
        .name      = "hello-world",
        .vendor    = "intp examples",
        .license   = "MIT",
        .version   = "0.1.0",
        .kind      = INTP_PLUGIN_KIND_METRIC_PROVIDER,
        .metrics   = hello_metrics,
        .vt.metric_provider = {
                .init     = hello_init,
                .sample   = hello_sample,
                .shutdown = hello_shutdown,
        },
);
```

Build it as a shared object named `intp-plugin-<name>.so` and drop it in
one of the plugin directories above:

```bash
gcc -shared -fPIC -o intp-plugin-hello-world.so hello-world.c \
    $(pkg-config --cflags --libs intp)
```

`intp --format jsonl` includes its metric in the stream.

---

## Skeleton for a backend plugin

Not loaded yet (see [The three plugin kinds](#the-three-plugin-kinds)).
A backend declares which core metric it backs (`backs = "blk"`) plus a
priority hint and a probe function. The registry inserts it into the
metric's backend list at the priority position, and the runtime
selection logic picks it (or doesn't) based on its probe result.

```c
INTP_PLUGIN_DEFINE(
        .name = "blk-ebpf-iouring",
        ...
        .kind = INTP_PLUGIN_KIND_BACKEND,
        .vt.backend = {
                .backs    = "blk",
                .priority = INTP_PRIORITY_HIGH,
                .probe    = blk_eiou_probe,
                .init     = blk_eiou_init,
                .sample   = blk_eiou_sample,
                .shutdown = blk_eiou_shutdown,
        },
);
```

Backends do not declare schema (they back a metric whose schema is
already declared by core); they declare *capabilities* the host must
have for `probe()` to succeed.

---

## Skeleton for an output_sink plugin

Not loaded yet (see [The three plugin kinds](#the-three-plugin-kinds)).
Output sinks consume the merged sample stream through `open`, `emit` and
`close`, and are to be selected by `--format <name>`.

```c
INTP_PLUGIN_DEFINE(
        .name = "csv-extended",
        ...
        .kind = INTP_PLUGIN_KIND_OUTPUT_SINK,
        .vt.output = {
                .format_name = "csv-extended",
                .open        = csvx_open,
                .emit        = csvx_emit,
                .close       = csvx_close,
        },
);
```

---

## Capability declarations

Be specific. Before it calls `init()`, the loader checks `needs_btf` and
`needs_paths` and skips the plugin if the host lacks them. It does not
check `min_kernel`, `needs_capabilities` and `vendor_filter` yet: declare
them, but also test them in `init()` and return non-zero when the plugin
cannot work.

An example of a well-formed declaration:

```c
.requires = {
        .min_kernel       = "5.8",
        .needs_btf        = true,
        .needs_capabilities = INTP_CAP_BPF | INTP_CAP_PERFMON,
        .needs_paths = (const char *[]) {
                "/sys/fs/resctrl/info/L3/num_closids",
                NULL
        },
        .vendor_filter = INTP_VENDOR_INTEL | INTP_VENDOR_AMD,
},
```

Avoid declaring more than you need. The bar is "init() will fail
without this", not "I might use this".

---

## Testing your plugin

- **Self-test**: implement `intp_plugin_self_test()` and exercise the
  happy path. The loader runs it before registering. A failing self-
  test is reported but does *not* block the rest of `intp` from
  starting; only your plugin is skipped.
- **Fixture-driven unit tests**: see `tests/unit/` for the harness.
  You can ship them in your plugin's repo or upstream them under
  `tests/plugin-abi/<plugin-name>/`.
- **Integration**: run `intp --plugin-dir <build-dir>
  --enable-plugin=<your-name> --format jsonl` and confirm your
  metrics appear and the schema is valid.
- **ABI**: link against the system `libintp` headers and run
  `abidiff` against the previous tag. Breaking ABI in a minor release
  is not OK after 1.0.

---

## Submitting your plugin

You do **not** have to upstream a plugin into the `intp` repository.
That is the point of the ABI: third-party plugins live wherever
their authors prefer.

If you do want yours listed in the official plugin registry, open a
PR adding a one-line entry under the *Community plugins* section
below. Requirements:

- OSI-approved license (declare it via the SPDX identifier in the
  descriptor).
- Listed source-code repository.
- Maintainer commits to addressing breaking ABI changes within one
  release cycle of the relevant `intp` major version.

---

## In-tree provider: portable metrics

`src/plugins/portable-metrics/` is the one metric provider shipped in
tree (ADR-0009). It publishes `system.portable.*` behind
`--experimental --portable-metrics` (ADR-0008): `schedlat`, `psi_mem`,
`membw_est`, `psi_io`, `schedthr`, `steal` and two scheduling-regime
rates, `psp` and `idle_preempt`. All but `membw_est` need no PMU, so they
stay observable inside a KVM guest; `membw_est` needs a virtual PMU
there. `idle_preempt` needs eBPF and reads unavailable without it. Each
metric has its own fallback chain mixing the two across-intp
lineages: eBPF backends that read the v3.3 counters the shared loader
collects, and the v2.1 stable-ABI readers, with `schedlat` and `psp`
read per thread (ADR-0013). `--engine` and `--force-backend` apply to
these chains too; see
[METRICS.md](METRICS.md#backend-selection-per-metric). The fence lifts
per metric once the validation verdicts are final (ADR-0012). These
findings bound how to read them:

- **`psi_mem` is not a bandwidth signal.** PSI memory pressure tracks
  capacity stalls; it does not register memory-bandwidth saturation.
- **Measuring can change a network load**, and with it `membw_est`, `llcmr`
  and `mbw`. On the load that was tested, the counters of `llcmr` and
  `membw_est` lowered its cache misses, and the eBPF network hooks raised
  them again in part ([METRICS.md](METRICS.md#effect-on-the-load)). A
  reading with `membw_est` > 0 while `mbw` and `llcmr` are near zero is
  uncorroborated and must not back an absolute bandwidth claim.
- **`membw_est` counts demand reads only.** Hardware prefetches and
  writes, which move most of the data of a streaming load, are not in the
  event. On a 2x Xeon Silver 4514Y host it read 5.4 GB/s for stress-ng
  `--stream` while the memory controllers moved 53 GB/s, and 6.1 GB/s for
  a sequential reader that moved 41 GB/s. Compare it between runs of one
  workload, not between workloads; use `mbw` where RDT is available. A
  KVM guest does not have that event and counts the architectural
  cache-misses instead, which on Intel include part of the writes and
  prefetches, so its values are not comparable with those of a host. It is
  unavailable where the kernel has no event for the misses of the
  last-level cache: on AMD, and on some ARM CPUs.

Magnitudes of the portable set inside a guest rank workloads but do not
transfer to host readings.

## Community plugins

| Plugin name | Author | Repository | License | Status |
|-------------|--------|------------|---------|--------|
| _(none yet)_ |        |            |         |        |
