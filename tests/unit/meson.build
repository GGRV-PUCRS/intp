test_unit_metrics = executable(
        'test-unit-metrics',
        'test_metrics.c',
        include_directories: [intp_include, test_common_inc],
        link_with: libintp,
        install: false,
)

test('metrics/core-metric-names',
     test_unit_metrics,
     suite: 'unit',
     env: { 'INTP_TEST_FIXTURE_DIR': meson.project_source_root() / 'tests/fixtures' },
)

test_unit_units = executable(
        'test-unit-units',
        'test_units.c',
        include_directories: [intp_include, test_common_inc],
        link_with: libintp,
        install: false,
)

test('metrics/unit-names',
     test_unit_units,
     suite: 'unit',
)

test_unit_version = executable(
        'test-unit-version',
        'test_version.c',
        include_directories: [intp_include, test_common_inc],
        link_with: libintp,
        install: false,
)

test('lib/version-string',
     test_unit_version,
     suite: 'unit',
)

test_unit_probe = executable(
        'test-unit-probe',
        'test_probe.c',
        include_directories: [intp_include, test_common_inc],
        link_with: libintp,
        install: false,
)

test('lib/probe-ebpf-reason',
     test_unit_probe,
     suite: 'unit',
)

# Registry/dispatcher tests link the internal static archive
# (link_whole) so their fake backends land in the same linker section
# the registry walks; the shared library cannot see test-registered
# backends across the .so boundary.
test_unit_registry = executable(
        'test-unit-registry',
        'test_registry.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('core/registry-selection',
     test_unit_registry,
     suite: 'unit',
)

test_unit_dispatcher = executable(
        'test-unit-dispatcher',
        'test_dispatcher.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('core/dispatcher-sampling',
     test_unit_dispatcher,
     suite: 'unit',
)

test_unit_llcocc_proxy = executable(
        'test-unit-llcocc-proxy',
        'test_llcocc_proxy.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('backends/llcocc-proxy',
     test_unit_llcocc_proxy,
     suite: 'unit',
)

test_unit_procutil = executable(
        'test-unit-procutil',
        'test_procutil.c',
        include_directories: [test_common_inc],
        dependencies: [intp_internal_dep, dependency('threads')],
        install: false,
)

test('backends/procutil-parsers',
     test_unit_procutil,
     suite: 'unit',
)

# The backends that read cpu.stat, io.stat and *.pressure, on a directory
# with files in their format.
test_unit_cgroup_counters = executable(
        'test-unit-cgroup-counters',
        'test_cgroup_counters.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('backends/cgroup-counters',
     test_unit_cgroup_counters,
     suite: 'unit',
)

# The backends that read counters of /proc and /sys, on files of the test.
test_unit_proc_counters = executable(
        'test-unit-proc-counters',
        'test_proc_counters.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('backends/proc-counters',
     test_unit_proc_counters,
     suite: 'unit',
)

test_unit_resctrl = executable(
        'test-unit-resctrl',
        'test_resctrl.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('backends/resctrl-groups',
     test_unit_resctrl,
     suite: 'unit',
)

test_unit_netp_ifaces = executable(
        'test-unit-netp-ifaces',
        'test_netp_ifaces.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('backends/netp-interfaces',
     test_unit_netp_ifaces,
     suite: 'unit',
)

test_unit_detect = executable(
        'test-unit-detect',
        'test_detect.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('core/detect-invariants',
     test_unit_detect,
     suite: 'unit',
)

test_unit_tsv_legacy = executable(
        'test-unit-tsv-legacy',
        'test_tsv_legacy.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('output/tsv-legacy-golden',
     test_unit_tsv_legacy,
     suite: 'unit',
)

test_unit_target = executable(
        'test-unit-target',
        'test_target.c',
        include_directories: [test_common_inc],
        dependencies: [intp_internal_dep, dependency('threads')],
        install: false,
)

test('core/target-parsing',
     test_unit_target,
     suite: 'unit',
)

test_unit_portable = executable(
        'test-unit-portable',
        'test_portable.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('plugins/portable-provider',
     test_unit_portable,
     suite: 'unit',
)

# AUTO-engine defer rules of the real eBPF backends (ADR-0013); SKIPs
# (77) in a -Dwith_ebpf=disabled build.
test_unit_defer = executable(
        'test-unit-defer',
        'test_defer.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('core/ebpf-defer-rules',
     test_unit_defer,
     suite: 'unit',
)

# The share of a cgroup in nets, with the counters of the BPF programs made up.
test_unit_nets_share = executable(
        'test-unit-nets-share',
        'test_nets_share.c',
        files(meson.project_source_root() / 'src/backends/ebpf/nets_ebpf.c'),
        include_directories: [test_common_inc, intp_include],
        install: false,
)

test('backends/nets-share',
     test_unit_nets_share,
     suite: 'unit',
)

# Compiles the CLI's serve-URI parser directly (it is pure / standalone).
test_unit_serve_uri = executable(
        'test-unit-serve-uri',
        'test_parse_serve_uri.c',
        files(meson.project_source_root() / 'src/cli/serve_uri.c'),
        include_directories: [test_common_inc,
                              include_directories('../../src/cli')],
        install: false,
)

test('cli/parse-serve-uri',
     test_unit_serve_uri,
     suite: 'unit',
)

# OTLP/JSON serializer (pure; no libcurl) — runs regardless of with_otel.
test_unit_otlp_json = executable(
        'test-unit-otlp-json',
        'test_otlp_json.c',
        files(meson.project_source_root() / 'src/cli/otlp_json.c',
              meson.project_source_root() / 'src/output/json.c'),
        include_directories: [test_common_inc, intp_include,
                              include_directories('../../src/cli')],
        install: false,
)

test('cli/otlp-json',
     test_unit_otlp_json,
     suite: 'unit',
)

test_unit_jsonl = executable(
        'test-unit-jsonl',
        'test_jsonl_golden.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('output/jsonl-golden',
     test_unit_jsonl,
     suite: 'unit',
)

test_unit_prometheus_fmt = executable(
        'test-unit-prometheus-fmt',
        'test_prometheus_fmt.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('output/prometheus-fmt',
     test_unit_prometheus_fmt,
     suite: 'unit',
)

# Uncore IMC CAS_COUNT encoding from the kernel's sysfs aliases
# (ADR-0016), on fake sysfs trees.
test_unit_perfev_alias = executable(
        'test-unit-perfev-alias',
        'test_perfev_alias.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('backends/perfev-alias',
     test_unit_perfev_alias,
     suite: 'unit',
     env: { 'INTP_TEST_FIXTURE_DIR': meson.project_source_root() / 'tests/fixtures' },
)

# CPU and thread lists for the LL-cache events (one pair per online CPU,
# not CPU 0 only; one per thread of a process, not its main thread only).
test_unit_perfev_cpus = executable(
        'test-unit-perfev-cpus',
        'test_perfev_cpus.c',
        include_directories: [test_common_inc],
        dependencies: [intp_internal_dep, dependency('threads')],
        install: false,
)

test('backends/perfev-cpus',
     test_unit_perfev_cpus,
     suite: 'unit',
)

# The counters of a target: which are opened, and what they read when the
# PMU is shared (pipes stand for the counters).
test_unit_perfev_set = executable(
        'test-unit-perfev-set',
        'test_perfev_set.c',
        include_directories: [test_common_inc],
        dependencies: [intp_internal_dep],
        install: false,
)

test('backends/perfev-set',
     test_unit_perfev_set,
     suite: 'unit',
)

# What intp says when it starts of values that go by a guess.
test_unit_caveats = executable(
        'test-unit-caveats',
        'test_caveats.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('core/caveats',
     test_unit_caveats,
     suite: 'unit',
)

# The cache events of Intel, AMD and ARM, with a syscall() of the test.
test_unit_cpu_vendor = executable(
        'test-unit-cpu-vendor',
        'test_cpu_vendor.c',
        include_directories: [test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('backends/cpu-vendor',
     test_unit_cpu_vendor,
     suite: 'unit',
)

test_unit_plugin_abi = executable(
        'test-unit-plugin-abi',
        'test_plugin_abi.c',
        include_directories: [intp_include, test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('core/plugin-abi',
     test_unit_plugin_abi,
     suite: 'unit',
)

# The directories of the plugins, also when intp can have more rights than the
# user who started it.
test_unit_plugin_dirs = executable(
        'test-unit-plugin-dirs',
        'test_plugin_dirs.c',
        include_directories: [intp_include, test_common_inc],
        dependencies: intp_internal_dep,
        install: false,
)

test('core/plugin-dirs',
     test_unit_plugin_dirs,
     suite: 'unit',
)
