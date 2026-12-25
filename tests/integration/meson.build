# tests/integration/meson.build — CLI-level smoke tests against the
# `intp` binary as built. Each test invokes the binary with specific
# flags and asserts on its exit code (and, optionally, its output).

python = import('python').find_installation()

# `intp --version` exits 0 and prints something sensible.
test('cli/version-exits-0',
     find_program('sh'),
     args: ['-c', '@0@ --version | grep -q "^intp "'.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# `intp --help` exits 0 and describes the tool.
test('cli/help-exits-0',
     find_program('sh'),
     args: ['-c',
            '@0@ --help | grep -q "interference profiler"'.format(
                meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# `intp --print-schema` exits 0 and lists the seven core metrics.
test('cli/print-schema-lists-7-core-metrics',
     find_program('sh'),
     args: ['-c',
            '@0@ --print-schema | grep -c "system.interference\\." | grep -qx 7'.format(
                meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# --print-schema tells the reason of each backend that is not in use, once,
# also after --force-backend. Up to 0.11.0 the forced one was among them, and
# the one that it replaced was not.
test('cli/force-backend-in-schema',
     find_program('sh'),
     args: ['-c', '''
        CPU=$(@0@ -p $$ --force-backend cpu:procfs_system --print-schema |
                sed -n '/interference.cpu"/,/^    }/p')
        used=$(echo "$CPU" | grep '^      "backend"')
        others=$(echo "$CPU" | grep '^        {')
        echo "$used" | grep -q '"procfs_system"' || exit 1
        echo "$others" | grep -q '"procfs_system"' && exit 1
        [ $(echo "$others" | grep -c '"procfs_pid".*was forced') -eq 1 ]
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# --disable-metric and --disable-backend also reach the portable metrics.
test('cli/disable-portable',
     find_program('sh'),
     args: ['-c', '''
        steal() {
                @0@ --experimental --portable-metrics --print-schema "$@" |
                        grep -A6 '"system.portable.steal"'
        }
        steal | grep -q '"backend": "proc_stat"' || exit 1
        steal --disable-metric steal | grep -q '"disabled": true' || exit 1
        steal --disable-backend proc_stat | grep -q '"available": false'
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# A name that no metric, backend or plugin has changes nothing, so intp says
# it. The names of the portable metrics are known without them too.
test('cli/unknown-names',
     find_program('sh'),
     args: ['-c', '''
        told() {
                @0@ --print-schema "$@" 2>&1 >/dev/null |
                        sed -n 's/^intp: \(--[^:]* [^ ]*\): no such.*/\1/p'
        }
        [ "$(told --disable-metric cpuu --disable-metric cpu \
                  --disable-metric steal)" = "--disable-metric cpuu" ] || exit 1
        [ "$(told --disable-backend cpu:diskstats --disable-backend diskstats \
                  --disable-backend steal:proc_stat)" = \
          "--disable-backend cpu:diskstats" ] || exit 1
        [ "$(told --enable-plugin nope)" = "--enable-plugin nope" ] || exit 1
        [ "$(told --disable-plugin nope)" = "--disable-plugin nope" ] || exit 1
        [ "$(told --force-backend system.interference.cpu:cgroup)" = \
          "--force-backend system.interference.cpu:cgroup" ] || exit 1
        # Not there, and not a directory.
        for dir in /nonexistent @0@; do
                @0@ --plugin-dir $dir --print-schema 2>&1 >/dev/null |
                        grep -q "^intp: --plugin-dir $dir: " || exit 1
        done
        # A plugin that is disabled is not even opened.
        dir=$(mktemp -d)
        trap 'rm "$dir"/*; rmdir "$dir"' EXIT
        echo broken > $dir/intp-plugin-broken.so
        broken() {
                @0@ -v --plugin-dir $dir --print-schema "$@" 2>&1 >/dev/null |
                        grep -c broken
        }
        [ "$(broken)" = 1 ] || exit 1
        [ "$(broken --disable-plugin broken)" = 0 ] || exit 1
        # A list without a name, no directory, and more names than intp takes.
        @0@ --enable-plugin , --print-schema >/dev/null 2>&1
        [ $? -eq 2 ] || exit 1
        @0@ --plugin-dir "" --print-schema >/dev/null 2>&1
        [ $? -eq 2 ] || exit 1
        # --force-backend took 16, and called the next one a bad spec.
        for arg in --disable-metric=cpu --force-backend=cpu:procfs_system; do
                set --
                while [ $# -lt 64 ]; do set -- "$@" $arg; done
                @0@ "$@" --print-schema >/dev/null 2>&1 || exit 1
                @0@ "$@" $arg --print-schema 2>&1 >/dev/null |
                        grep -q '^intp: more than 64 names' || exit 1
        done
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# Plugin loader (ADR-0004): with the hello-world example built, loading it
# via --plugin-dir publishes its metric (app.hello.tick, starting at 0,
# proving init + private storage + the sample loop) and lists it in
# --print-schema, and --disable-plugin suppresses it. --enable-plugin leaves
# out what is installed on this machine. Gated on with_examples (the .so must
# exist).
if get_option('with_examples')
        test('cli/plugin-loads-and-publishes',
             find_program('sh'),
             args: ['-c', '''
                BIN=@0@
                DIR=@1@
                run() { # sets OUT; an error of intp is one of the test
                        OUT=$($BIN --plugin-dir "$DIR" "$@") || exit 1
                }
                run -i 50ms -d 160ms -f jsonl
                echo "$OUT" | grep -q '"app.hello.tick":0' || exit 1
                # Its metric is enough to run.
                NONE=$(printf -- '--disable-metric=%s ' netp nets blk mbw llcmr llcocc cpu)
                run --enable-plugin hello-world $NONE -i 20ms -d 1ms -f jsonl
                echo "$OUT" | grep -q "app.hello.tick" || exit 1
                run --disable-plugin hello-world -i 20ms -d 1ms -f jsonl
                echo "$OUT" | grep -q "app.hello.tick" && exit 1
                schema() {
                        n=$1
                        shift
                        run --enable-plugin hello-world --print-schema "$@"
                        echo "$OUT" | @2@ -c "
import json, sys
m = json.load(sys.stdin)['metrics']
sys.exit(len(m) != $n or m['app.hello.tick']['plugin'] != 'hello-world')"
                }
                schema 8 || exit 1
                schema 16 --experimental --portable-metrics || exit 1
                for list in --enable-plugin --disable-plugin; do
                        ERR=$($BIN --plugin-dir "$DIR" $list hello-world,hello-world,nope --print-schema 2>&1 >/dev/null) || exit 1
                        echo "$ERR" | grep -q -e "$list nope: no such plugin" || exit 1
                        echo "$ERR" | grep -q hello-world && exit 1
                done
                exit 0
             '''.format(meson.project_build_root() / 'src/cli/intp',
                        meson.project_build_root() / 'examples/plugin-hello-world',
                        python.full_path())],
             suite: 'integration',
             depends: [intp_exe, hello_world_plugin],
        )
endif

# Plugins with metrics that intp must not take as they are.
test_plugins = []
too_long = 'app.'
foreach i : range(124)
        too_long += 'x'
endforeach
units = {'pressure': 'UNSPECIFIED', 'staleness': 'SECONDS'}
foreach name, metric : {
        'long': too_long,
        'many': '',
        'nameless': 'cpu',
        'own': 'system.portable.steal',
        'pressure': 'psi.mem',
        'punctuation': 'app.many-cpu',
        'staleness': 'scrape.staleness',
        'stops': 'app.stops.x',
}
        test_plugins += shared_module(
                'intp-plugin-' + name,
                metric == '' ? 'plugins/many.c' : 'plugins/one.c',
                include_directories: intp_include,
                link_with: libintp,
                c_args: ['-DNAME="' + name + '"', '-DMETRIC="' + metric + '"',
                         '-DUNIT=INTP_UNIT_' + units.get(name, 'RATIO')],
                gnu_symbol_visibility: 'hidden',
                name_prefix: '',
        )
endforeach
test('cli/plugin-metrics',
     python,
     args: [files('plugins.py'), intp_exe, meson.current_build_dir()],
     suite: 'integration',
     depends: test_plugins,
)

# The dashboards are what their script writes.
grafana = meson.project_source_root() / 'integrations/grafana'
test('grafana/dashboards',
     python,
     args: [files(grafana / 'dashboards.py'), '--check'],
     suite: 'integration',
)

# --serve: "serving" means that it answers and that a signal ends it, and an
# address that is taken is an error. The dashboards ask for what it exports.
if prometheus_enabled
        test('cli/serve',
             python,
             args: [files('serve.py'), intp_exe, meson.current_build_dir(),
                    files(grafana / 'dashboards/intp-host.json',
                          grafana / 'dashboards/intp-services.json')],
             suite: 'integration',
             depends: test_plugins,
        )
endif

# The live tests (root + real kernel) are in tests/regression/ and are
# registered in tests/meson.build, outside the default suite.

# Graceful degradation: on a host WITHOUT resctrl, the RDT-backed
# metrics must be (a) absent from the JSONL stream — never zero — and
# (b) explained in --print-schema. On resctrl-capable hosts the test
# SKIPs (exit 77): the positive RDT path belongs to the remote gate.
# mbw is pinned to its RDT backend: as root the uncore memory-controller
# counters (perf_uncore_imc and its AMD/ARM peers) would otherwise serve
# it, and the test is about the RDT path, not about mbw as a whole.
test('cli/degradation-no-resctrl',
     find_program('sh'),
     args: ['-c', '''
        BIN=@0@
        [ -d /sys/fs/resctrl/mon_groups ] && exit 77
        RDT_ONLY="--disable-backend perf_uncore_imc --disable-backend perf_amd_df --disable-backend perf_arm_cmn"
        OUT=$($BIN $RDT_ONLY -i 200ms -d 1 2>/dev/null)
        echo "$OUT" | grep -q "system.interference.cpu" || exit 1
        echo "$OUT" | grep -q "system.interference.mbw" && exit 1
        SCHEMA=$($BIN $RDT_ONLY --print-schema)
        echo "$SCHEMA" | grep -A4 "system.interference.mbw" | grep -q "available.: false" || exit 1
        exit 0
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# Experimental fences (ADR-0008): --target-vm and --portable-metrics
# refuse to run without --experimental, exit 2, and the refusal names
# the gate flag on stderr.
test('cli/target-vm-fenced-without-experimental',
     find_program('sh'),
     args: ['-c', '''
        BIN=@0@
        ERR=$($BIN --target-vm tap0 2>&1 >/dev/null)
        RC=$?
        [ $RC -eq 2 ] || exit 1
        echo "$ERR" | grep -q ..experimental || exit 1
        exit 0
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

test('cli/portable-metrics-fenced-without-experimental',
     find_program('sh'),
     args: ['-c', '''
        BIN=@0@
        ERR=$($BIN --portable-metrics 2>&1 >/dev/null)
        RC=$?
        [ $RC -eq 2 ] || exit 1
        echo "$ERR" | grep -q ..experimental || exit 1
        exit 0
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# Contract guard (ADR-0008 no-contamination): with the portable set
# enabled, tsv-legacy-v1 still emits EXACTLY the seven frozen columns —
# the portable values ride only in the namespaced formats.
test('cli/portable-metrics-keep-tsv-legacy-7-columns',
     find_program('sh'),
     args: ['-c', '''
        BIN=@0@
        OUT=$($BIN --experimental --portable-metrics -i 200ms -d 1 -f tsv-legacy-v1 2>/dev/null)
        RC=$?
        [ $RC -eq 0 ] || exit 1
        [ -n "$OUT" ] || exit 1
        echo "$OUT" | awk -F"	" "NF != 7 { bad = 1 } END { exit bad }" || exit 1
        exit 0
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# --cpu-norm (opt-in cgroup-capacity divisor for cpu): a bad mode is a
# usage error (exit 2); --print-schema declares the basis in use, online
# by default and the cgroup capacity (cpuset capped by cpu.max) when
# asked for. Uses a fake cgroup directory, so it runs unprivileged.
test('cli/cpu-norm-rejects-bad-mode',
     find_program('sh'),
     args: ['-c', '''
        BIN=@0@
        ERR=$($BIN --cpu-norm bogus 2>&1 >/dev/null)
        RC=$?
        [ $RC -eq 2 ] || exit 1
        echo "$ERR" | grep -q cpu-norm || exit 1
        exit 0
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

test('cli/cpu-norm-schema-declares-basis',
     find_program('sh'),
     args: ['-c', '''
        BIN=@0@
        T=$(mktemp -d) || exit 1
        trap 'rm -rf "$T"' EXIT
        : > "$T/cgroup.procs"
        printf 'usage_usec 1000\n' > "$T/cpu.stat"
        printf '0-3\n' > "$T/cpuset.cpus.effective"
        printf '150000 100000\n' > "$T/cpu.max"
        $BIN --print-schema | grep -q '"normalization": "online"' || exit 1
        $BIN -c "$T" --print-schema | grep -q '"normalization": "online"' || exit 1
        S=$($BIN -c "$T" --cpu-norm cgroup --print-schema) || exit 1
        echo "$S" | grep -q '"normalization": "cgroup"' || exit 1
        echo "$S" | grep -q '"normalization_cpus": 1.50' || exit 1
        exit 0
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# The samples have no place for it, so intp says when it starts which values go
# by a guess, such as the share of a link whose speed the kernel does not know.
# The schema has the same lines.
test('cli/caveats',
     find_program('sh'),
     args: ['-c', '''
        guess="^intp: netp: 100 % is a guess, .* lo "
        for format in jsonl tsv-legacy-v1; do
                @0@ --iface lo -f $format -i 20ms -d 1ms 2>&1 >/dev/null |
                        grep -q "$guess" || exit 1
                @0@ --iface lo --nic-speed-bps 1000 -f $format -i 20ms -d 1ms \
                        2>&1 >/dev/null | grep -q "$guess" && exit 1
        done
        # These two show it on their own.
        for what in --print-schema --list-backends; do
                @0@ --iface lo $what 2>&1 >/dev/null | grep -q "$guess" && exit 1
        done
        @0@ --iface lo --print-schema |
                grep -q '^    "netp: 100 % is a guess, .* lo ' || exit 1
        # Of the whole host, although the target is a process: two that always
        # are, and one that is not where the kernel has the times of a thread.
        host=$(@0@ -p $$ --engine=stable --experimental --portable-metrics \
                -i 20ms -d 1ms 2>&1 >/dev/null |
                sed -n 's/^intp: \(.*\): of the whole host.*/, \1,/p')
        for metric in nets steal; do
                case "$host" in *", $metric,"*) ;; *) exit 1 ;; esac
        done
        case "$host" in *", psp,"*) exit 1 ;; esac
        # The kernel has 0 there when it does not count (CONFIG_SCHED_INFO).
        if read -r _ _ runs < /proc/self/schedstat && [ "$runs" -gt 0 ]; then
                case "$host" in *", schedlat,"*) exit 1 ;; esac
        fi
        exit 0
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# When no process of the target is left, there is nothing to measure any more.
# intp says so once, and gives no value for it. Through 0.12.0 cpu went on
# with 0.
test('cli/target-ended',
     find_program('sh'),
     args: ['-c', '''
        # How often it says so when $pid ends after the first sample.
        said() {
                { @0@ --pids "$1" -f jsonl -i 50ms -d "$2" 2>&3 |
                        { read -r sample; kill $pid; cat >/dev/null; }
                } 3>&1 | grep -c "^intp: the target has ended"
        }
        sleep 60 & pid=$!
        [ "$(said $pid 2s)" -eq 1 ] || exit 1
        sleep 60 & pid=$!
        [ "$(said $pid,$$ 500ms)" -eq 0 ] || exit 1
        # No value from the second sample without it on.
        silent() {
                @0@ --experimental --portable-metrics --pid $1 -f prometheus \
                                -i 50ms -d 1s 2>/dev/null |
                        { read -r line; kill $1; cat; } |
                        awk '/^intp_target_up/ { if ($2) up++; else gone++ }
                             /^intp_(cpu_ratio|schedlat|psp)/ {
                                     if (gone > 1) after++; else before++ }
                             END { exit !(up && before && gone > 1 && !after) }'
        }
        sleep 60 & silent $! || exit 1
        # Its parent does not collect it: it stays in /proc.
        set -- $(sh -c 'sleep 60 >/dev/null & echo $! $$
                        exec sleep 60 >/dev/null' &)
        silent $1; rc=$?
        kill $2
        exit $rc
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# When the output cannot be written, as on a full disk, intp says so and stops.
# Up to 0.11.0 it lost the samples without a word.
test('cli/full-disk',
     find_program('sh'),
     args: ['-c', '''
        [ -c /dev/full ] || exit 77
        for what in "-f jsonl" "-f tsv-legacy-v1" "-f prometheus" \
                    --print-schema --list-backends; do
                err=$(@0@ -i 20ms -d 5s $what 2>&1 >/dev/full)
                [ $? -eq 1 ] && echo "$err" | grep -q "cannot write" && continue
                echo "$what: $err"
                exit 1
        done
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)

# What does not exist, or is not a number, is refused (exit 1 and 2). Up to
# 0.10.2 intp measured the whole host instead, or took the 10 of "10G".
test('cli/refuses-bad-targets-and-values',
     find_program('sh'),
     args: ['-c', '''
        BIN=@0@
        refuse() {
                want=$1
                shift
                out=$($BIN -i 20ms -d 20ms "$@" 2>/dev/null)
                rc=$?
                [ $rc -eq $want ] && [ -z "$out" ] && return
                echo "exit $rc, expected $want: intp $*"
                exit 1
        }
        refuse 1 -p 999999999
        refuse 1 --pids 999999999
        refuse 1 --comm no-such-comm
        refuse 1 -c /sys/fs/cgroup/no-such-cgroup
        refuse 1 --experimental --target-vm no-such-tap
        refuse 1 --experimental --target-vm lo -p 999999999
        refuse 1 --iface no-such-iface
        refuse 1 --disk no-such-disk
        refuse 1 --disk /dev/null
        refuse 1 --disk .
        refuse 2 --pids $$,x
        refuse 2 --nic-speed-bps 10G
        refuse 2 --mem-bw-max-bps -1
        refuse 2 --tap-iface lo
        refuse 2 -c /sys/fs/cgroup -p $$
        refuse 2 -p $$ -c /sys/fs/cgroup
        refuse 2 --pids $$ --target-container /sys/fs/cgroup
        refuse 2 --experimental --target-vm lo -c /sys/fs/cgroup --comm sh
        refuse 2 -d nan
        refuse 2 unexpected
        [ -n "$($BIN --pids $$,$$ --iface lo --nic-speed-bps 1000 -i 20ms -d 20ms 2>/dev/null)" ]
     '''.format(meson.project_build_root() / 'src/cli/intp')],
     suite: 'integration',
     depends: intp_exe,
)
