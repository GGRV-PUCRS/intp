# Changelog

All notable changes to `intp` are documented here.

The format follows [Keep a Changelog 1.1.0](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning 2.0.0](https://semver.org/spec/v2.0.0.html).

Pre-1.0 releases (`0.x`) have no API or ABI stability guarantees. The
plugin ABI freezes at `1.0.0`; before that, breaking changes can land
in any minor release and will be flagged in the relevant section below.

## [Unreleased]

## [0.13.0] — 2026-12-28

Corrects readings of a target that has ended or that another program counts
too, and a flaw in how an `intp` with file capabilities loads plugins (see
Security). It adds two Grafana dashboards and says in more places what a value
stands for. This is a minor release because of two changes for plugins and
their names in Prometheus, both marked **Breaking**. The pin moves to
across-intp `v0.3.1`. Like every release it is gated on the RDT host
(`tests/regression/run-remote-gate.sh`) before it is tagged.

### Added

- [`integrations/grafana/`](integrations/grafana/) has two Grafana dashboards
  for `intp --serve`, fed by Prometheus: one for a host, and one for its
  services, each measured by an `intp` of its own. The scrape config and the
  files that set up Grafana are there too.
- With a cgroup or processes as the target, `--serve` and `--format prometheus`
  have the series `intp_target_up`: 0 while the cgroup, or every process, is
  gone.
- The series `intp_metric_info`, for each core and portable metric, says in its
  labels what measures it, of what, and whether its 100 % is a guess. Up to now
  only `--print-schema` and the messages of the start said that `nets` of a
  service is the one of the whole host without eBPF. The dashboards go by it.
- When it starts, intp also says that the target is the root of all cgroups, and
  so the whole host, as with the path that a stopped container has; that `netp`
  counts what passes through several interfaces, as the packets of a container
  do, for each of them, and which options count it once; that 100 % of `netp` is
  a guess where the default route is on a tunnel, or on a bridge with
  containers; and that `netp` without eBPF is not that of the host where intp
  runs in a network namespace of its own, as in a container. Its `scope` is then
  `netns`, and no longer `system`.
- `--print-schema` has these messages too (`caveats`), the `scope` of the
  portable metrics, and what 100 % is of `netp` and of the `blk` of a cgroup
  without eBPF (`ceiling_bps`, `ceiling_source`, `ceiling_fallback`).

### Changed

- Synced with across-intp `v0.3.1` (`af5e3546d434`,
  [ADR-0022](docs/design/0022-resync-across-intp-v0.3.1.md)). The variants
  there have the corrections of 0.11.0 and 0.12.0 now, and a comparison of the
  sources found the same measuring code on both sides, apart from the
  correction of `membw_est` below. Nothing had to be ported to intp.
- `SECURITY.md` says which versions get security fixes, and `CONTRIBUTING.md`
  how changes are reviewed while `intp` has one maintainer.
- METRICS says that 100 % of `blk` is one request at every moment, and not the
  limit of an SSD or of several disks. It called `blk` a share of the queue
  capacity of the block layer.
- METRICS says that `llcocc` can fall while a program reads from a disk, and
  that this is not free cache. This goes for earlier releases too.
- The example unit `intp-collector.service` listens on port 10067 and samples
  every 5 s. It was 9100, which is also the port of node_exporter, and 1 s. The
  default of `--serve` is still 9100. Where the unit is already installed, copy
  the new one, run `systemctl daemon-reload` and `systemctl restart
  intp-collector`, and change the port in the scrape config.
- **Breaking:** in Prometheus a metric of a plugin has its whole name:
  `app.hello.tick` is `intp_app_hello_tick_total`, and was `intp_tick_total`.
  By its last part alone, `app.web.cpu` had the name of the core metric `cpu`.
- **Breaking:** intp skips a plugin that declares a metric in
  `system.portable.*`, one without a namespace, such as `cpu`, one with a name of
  more than 127 characters, or one whose name in Prometheus another metric has,
  and says so. It leaves out what a plugin publishes without declaring it, or in
  another unit than it declares.

### Fixed

- In 0.12.0, `llcmr` and `membw_est` of the whole host, and its `mbw` from the
  memory controllers, could be missing in every sample while any program
  counted a cgroup, as another `intp` with `-c` does. This happened when a load
  on some CPU slept and woke up very often: the kernel then stops the clock of
  the counters of that CPU for a moment each time, and intp took them for
  counters that had ended. The values that intp did give were right. On Linux
  6.2 to 6.6.1 and Red Hat Enterprise Linux 9.3 and 9.4 `mbw` can still be
  missing, since the kernel stops those counters too.
- In 0.12.0, the experimental `membw_est` of a cgroup could be too high, without
  a warning. The kernel can go on with the time of a counter on a CPU that the
  cgroup has left, and intp took this for time in which the counter had waited
  for its turn. It now measures the time of the cgroup on each CPU with a clock
  of its own. On a host with 64 CPUs, where a load of six threads moves
  3.0 GB/s, many samples read 3.5 and one read 39, and all of them more than 9
  while `perf stat` counted two events of the cgroup too. `llcmr`, a ratio of
  two such counts, was right.
- The example unit `intp-collector.service` has resctrl mounted, by the new
  `sys-fs-resctrl.mount`, which is installed with it. Nothing mounts it at
  boot: `llcocc` then repeated `llcmr`, and with `User=root` systemd ended intp
  again and again, since intp tried to mount it, which the unit forbids.
- When all processes of the target had ended, `cpu` read 0 from then on, like
  that of a process at rest, next to counters of what the processes had started.
  After the sample in which they end, no metric of the processes has a value any
  more: `--cgroup` measures what they started, too. When the cgroup of the target
  goes, intp says so: up to now only the metrics of the whole host went on,
  without a word.
- When another thread than the first of a process called `exec()` at the moment
  of a sample, intp could take the process for ended, and say that the target had
  ended while it ran. This was rare: at one sample a second, less than one in a
  million such calls.
- `intp_sample_find()` returned a metric without a value too, which a program
  then read as 0. It returns NULL, as `intp/metrics.h` says.
- A plugin could replace the value of a core metric, without a word.
- When a metric of a plugin was not a number, such as 0/0, Prometheus refused
  the whole page of `--serve`. Such a metric has no value now, in all formats.
- `--serve` had 64 metrics at most, and `intp_schema_get()` 47. With more of
  them from plugins the last ones were missing, without a word.
- When a plugin fails 8 times in a row, intp stops calling it. It says so now
  without `-v` too.
- For `--iface` and `--disk` with eBPF, which counts all interfaces and disks,
  intp named `--engine=stable`, which gives up eBPF for the other metrics too.
  It names `--force-backend netp:procfs` and `--force-backend blk:diskstats`.
- JSONL has `0.0` and `1.0` where it had `0` and `1`. Elasticsearch takes the
  type of a field from its first value: when that was a `0`, it stored all later
  values of the metric without their decimals, so as 0.

### Security

- From 0.10.0-beta1 to 0.12.0, an `intp` with file capabilities (`setcap`), or
  another program with them that uses `libintp`, loaded plugins from the
  directories of whoever started it. This let any user run code of their own with
  these capabilities. The packages of this project set none. Such a program now
  ignores these directories, as a setuid one always did. The same goes for one
  that is setgid, and for one that a rule of SELinux (without `noatsecure`) or
  AppArmor (such as `Px`) moves to another domain. `intp -v` says so. The plugins
  of such a program belong in `/usr/local/lib/intp/plugins`.

## [0.12.0] — 2026-12-24

Corrects what 0.11.0 only documented or left open, and what a review of
every backend found. The readings under Fixed were wrong without a warning:
do not compare those with earlier releases. A metric that cannot be read
right for a sample is now missing from it. This is a minor release because
it removes two backends and refuses some options and values that intp
ignored; both are marked **Breaking**. The pin stays at across-intp
`v0.2.6`. Like every release it is gated on the RDT host
(`tests/regression/run-remote-gate.sh`) before it is tagged.

### Added

- `mbw` and `llcocc` measure a target whose cache or memory bandwidth is
  limited (CAT, MBA). intp makes a monitoring group in each control group
  that has a thread of the target, which takes one RMID each, and adds them
  up. `mbw` was unavailable for such a target, and `llcocc` was the `llcmr`
  proxy.
- When it starts to sample or to serve, intp says on stderr which values go by
  a guess, such as `netp` where the kernel does not know the speed of the link
  and `mbw` where the speed of the memory is not known. It also names those of
  more or less than the target, such as those of the whole host, and those
  that are not what the metric stands for, such as `llcmr` of a lower cache
  level, `llcocc` where it repeats `llcmr`, and `schedlat` from PSI. For a
  cgroup or processes it says that the counters of `llcmr` and `membw_est` can
  change a network load. It says when `blk` is of all disks although `--disk`
  names one, or `netp` of all interfaces with `--iface`, and when `blk` from
  eBPF is without the `pmem` disks of the host. It names what the kernel does
  not measure in time: `nets` and `blk` without eBPF, which go by its clock
  tick, `cpu` of the whole host when it was started with `nohz=off`, `cpu` of
  a process or a cgroup on CPUs with `nohz_full`, and that of real-time tasks
  from BPF programs before Linux 5.16. And it warns that `schedlat` per thread
  can be far too high from Linux 6.12 on, which counts some of the time that a
  thread slept as waiting. This goes for earlier releases too. The status
  `degraded` and the notes that earlier entries here speak of never reached
  any output.
- intp says when the last process of the target has ended.
- `--print-schema` lists the metrics of plugins, each with its unit and the
  name of the plugin.
- `--iface` and `--target-vm` take an alternative name of an interface of
  any length. They took up to 15 characters.

### Changed

- `--disable-metric` and `--disable-backend` reach the portable metrics
  too. `--disable-backend perf_hwcache`, a name that `llcmr` and `membw_est`
  share, now disables both; `llcmr:perf_hwcache` is the first one only.
- intp says when no metric, backend or plugin has a name given to
  `--disable-metric`, `--disable-backend`, `--disable-plugin` or
  `--enable-plugin`, and when the directory of `--plugin-dir` cannot be
  read. **Breaking:** more than 64 names, an empty one for a plugin, and an
  empty `--plugin-dir` are usage errors.
- **Breaking:** a cgroup and processes as the target of one run are a usage
  error. intp measured only one of the two, and with `--pid` the one that came
  last. `--pid` with `--target-vm` counts as `--pids` does. intp ignored it, so
  `cpu` and the other metrics, except `netp`, were those of the whole host.
- When a backend given to `--force-backend` is disabled or does not start,
  intp says so and selects as usual. It tried only the backends after that
  one, and it used a forced backend even when its metric was disabled.
- With a process target, `--engine=ebpf` gives `llcmr` and `membw_est` of
  the process. It gave those of the whole host.
- The reason `init failed` in `--print-schema`, in `--list-backends` and in
  the messages says why, such as `init failed: Too many open files`.
- Without eBPF, `netp` of the whole host comes from the backend `procfs` and
  not from `sysfs`. Both have the same counters, but only the first one is
  always about the network namespace of intp (see under Fixed).
- With a process target, `mbw` and `llcocc` look at every thread of the target
  at each sample (see under Fixed). This takes about 0.1 s for 4000 threads, so
  at a short interval intp takes fewer samples of such a target.
- `intp_open()` returns `-ESTALE` when the target cgroup is removed and
  created again each time that intp tries to open it.
- intp names its resctrl groups `intp_v2_rdt_<PID>_ns<PID namespace>`, and
  locks them as long as it runs. The next intp removes one that nobody has
  locked. The name was `intp_v2_rdt_<PID>`.
- METRICS says how much intp itself changed a network load: with its cgroup
  as the target, `llcmr` read 3 to 5 percentage points lower by default, and
  6 to 8 lower with `--engine=stable` and the portable metrics, than the 30
  to 33 % of the load alone. METRICS said that `membw_est` reads several
  times higher with the eBPF network hooks, and PLUGINS that the seven
  canonical metrics are unaffected.
- `debian/changelog` starts at 0.12.0-1, since 0.11.0-1 did not enter Debian.
- The PPA follows the releases again. It stayed at 0.10.2 while 0.11.0 came
  out. `sudo apt upgrade` upgrades from there, but keeps intp back where
  `libintp1` or `intp-plugin-bpftrace` is installed, which later versions do
  not have: `sudo apt install intp` removes them and upgrades.
- README and `CITATION.cff` give the version DOI of 0.11.0,
  10.5281/zenodo.25565286. Those of 0.10.2 and 0.10.1 stay listed.

### Removed

- **Breaking:** the backends `ebpf_perf` of `llcmr` and `ebpf_llc_misses`
  of `membw_est`, which sampled (see the first item under Fixed). Both
  engines now use the backends that count
  ([ADR-0021](docs/design/0021-count-llc-events.md)). intp says so when
  `--force-backend` or `--disable-backend` names one of them.

### Fixed

- `llcmr` with eBPF, the default for the whole host and for a cgroup on bare
  metal, and `membw_est` with `--engine=ebpf` count every cache event. They
  sampled one in 1000, and the kernel limits how often. Above that limit
  `llcmr` read 100 % where `perf stat` read 26 %, and `membw_est` stopped at
  5 GB/s for four CPUs. The sampling also took 3 to 5 % of the speed of the
  load. Every release since 0.9.0 has this.
- After a sample in which a metric could not be read, or when intp itself
  had been stopped or had no CPU to run on, the next value covered several
  intervals and was divided by one. `cpu`, `blk`, `mbw`, the packets
  fallback of `nets`, the metrics from BPF programs and most portable ones
  read too high, up to their limit. Each value is now divided by the time
  that it covers. The samples that intp could not take in time are left out;
  it took them all at once, over no time.
- `cpu` of the whole host, of a process and of the root cgroup, and `steal` are
  right for loads of short tasks. They were shares of the sum of all fields of
  `/proc/stat`, most of which the kernel counts only at its clock tick. A host
  that was 11 % busy could read 0, or up to 45 %, and a process that was 41 %
  busy up to 69 %. `nets` without eBPF no longer goes by that sum either, but
  still by the time in softirqs, which is one of those fields.
- At intervals of a few milliseconds the mean of `cpu`, and that of `blk`
  without eBPF, was far too low. The kernel can add more time at its clock tick
  than such a sample has; intp dropped what was too much, and now keeps it for
  the next one.
  At 1 ms a process that was busy on each of 4 CPUs read 14 to 20 %, and a disk
  that was always busy 25 %. Single samples of `cpu` still jump by 10 ms of CPU
  time, the step of `/proc`.
- `cpu` of a process target has no value for the sample in which a process
  ended. It left out what that process had used in that time, so it read 0 for
  a target of one process. Another program that gets the ID of a process that
  has ended is no longer measured.
- `membw_est` and `mbw` from the memory controllers are steady at short
  intervals on a busy machine, where intp can lose its CPU between two of the
  counters. With 28 GB/s on 64 CPUs, `membw_est` read 14 to 45 GB/s in samples
  of 10 ms. Each counter now goes by the time between its own readings. So
  does `mbw` from resctrl, which read too low or too high when the threads of
  the target took longer to look at, or the groups of the host to read, than in
  the sample before.
- When the target cgroup is created again, as at the restart of a service or
  a container, all metrics go on. With eBPF they read 0 until the end of the
  run, and so did the cache counters without it.
- `membw_est`, `llcmr` and `mbw` from the memory controllers are right when
  other profilers use the same counters, also for a process whose children
  live for a few milliseconds. With four intps on one load, `membw_est` read a
  third of its value.
- `llcmr`, `membw_est` and `mbw` from the memory controllers count every CPU
  after one had been offline, as all but one are in a suspend. They left it
  out to the end of the run. For a cgroup, `llcmr` and `membw_est` still do
  when it was back before the next sample.
- `llcmr`, `membw_est` and `mbw` from the memory controllers work with the
  capability `CAP_PERFMON`. intp asked for root, so `intp-collector.service`,
  which has a user of its own with that capability, went without the memory
  controllers, and without `llcmr` where eBPF did not give it.
- `intp-collector.service` also starts on a host without RDT. It asked for
  `/sys/fs/resctrl`, which is not there, so systemd ended it with the status
  226/NAMESPACE.
- `mbw` of the whole host counts every memory channel on AMD, from Zen to
  Zen 3. It counted one, which is an eighth on an EPYC. From Zen 4 on it
  comes from resctrl; intp counted the same event there, which is another one
  on these processors, even with resctrl at hand. On ARM `mbw` was always 0; it
  now counts the requests to the memory.
- On AMD, where a core counts nothing beyond its L2, and on ARM where the
  kernel has no event for the last-level cache, intp says that `llcmr` is that
  of a lower level, and `membw_est` is unavailable. They were given as those
  of the last-level cache. The
  backend `perf_raw` of `llcmr` is now for Intel only: its codes for AMD were
  those of another counter, and on ARM it read 0 where the CPU does not have
  the events; where it has them, `perf_hwcache` counts the same.
- `mbw` on AMD from Zen to Zen 3 is a share of the channels that the
  processor has, also when each of them has two DIMMs and there is no EDAC. It
  read half. On other hosts without EDAC, intp says that 100 % is a guess where
  it does not know how many channels a socket has, and where only the names of
  the DIMMs in dmidecode show that some share a channel: it goes by those then,
  and `mbw` reads higher than in 0.11.0. Where nothing shows that two share
  one, `mbw` still reads half.
- None of the corrections for AMD and ARM has been tried on such a host yet.
- `llcmr` and `membw_est` of a process target also count a thread that starts
  while intp opens the counters. So do those of a cgroup without root or
  `CAP_PERFMON`, which also go on when all the threads that were there have
  ended and others took their place; they read 0 to the end of the run.
- `mbw` from the memory controllers is unavailable when intp cannot open one
  of them. It left that one out.
- `cpu`, `nets` and `steal` count the time of KVM guests once. With guests on
  half of the CPUs, `cpu` read 67 % for the whole host, and 33 % for the
  process that ran them.
- `cpu` with `--cpu-norm=cgroup` follows a limit that changes while intp
  runs. It kept the one that it had read at the start. It also finds the
  limit in a container, whose cgroup looks like the root there, and that of a
  cgroup without the `cpuset` controller. For a cgroup v1 directory, whose
  limits intp does not read, and while cgroup v1 has the `cpu` or the
  `cpuset` controller, it is unavailable; it was a share of all CPUs.
- `cpu` of a cgroup or with eBPF and `schedlat` (not from PSI) use the number
  of CPUs that are online at the sample. They took it at the start, as `nets`
  without eBPF did: when a virtual machine got twice the CPUs, `cpu` read
  twice its value from then on, and `nets` half. With musl it was the number
  of CPUs that intp itself may run on.
- `cpu` of a cgroup v1 directory is its CPU time. It read the CPU time of the
  processes that were in it at the start.
- `blk` of a cgroup without eBPF counts the I/O on an LVM or LUKS volume, an
  md array or a loop device with direct I/O once. The kernel shows it for the
  volume and for
  the disks below, so `blk` read two to four times too high. With eBPF this
  went for loop devices and multipath, also for the whole host. RAM disks and
  zram no longer count for a cgroup either. The root
  cgroup has the counters of the disks in both places, so without eBPF its
  `blk` is now the busy time of the disks, as it is without a target.
- `blk` with eBPF finds a target cgroup without the `io` controller that is
  given through a cgroup namespace, a bind mount or the hybrid hierarchy. It
  read 0.
- With `--engine=ebpf`, `cpu` counts the tasks that are more than 16 levels
  below the target cgroup, and so do `schedlat`, `psp` and `idle_preempt`
  from BPF programs. They left those tasks out.
- `blk` without eBPF read 0, and then 99 %, when `/proc/diskstats` could not
  be read, and 0 when the disk was gone or when the kernel counts nothing for it
  (`queue/iostats` is 0, or it is a RAM disk). It is now unavailable, with a
  message in the last case. Without `--disk` it also counts disks whose name
  ends in a digit, such as `rbd0` and `nbd0`, and it counts an NVMe disk with
  several paths once.
- On Linux 5.0 to 5.17 and Red Hat Enterprise Linux 8, but not on the newest
  kernels of 8 and 9, `blk` without eBPF is no higher than the time that the
  requests took. These kernels count every clock tick in which one starts, so a
  disk that was busy for 5 % of the time read 99 %. They count the rest of the
  time when a request ends, or not at all: `blk` read next to nothing while one
  took longer than the interval, and now reads 99 % from the next sample on. It
  can still be too high when several short requests are at the disk at a time or
  when a long one ends, and too low for long ones that overlap.
- From Linux 6.10 on, and before with the stable updates of mid-2024, the
  kernel counts too little for a disk when several requests at a time go to one
  of its partitions: a disk that was busy for 94 % of the time read 50 %. `blk`
  without eBPF is now at least that of each partition. These kernels can also
  take a pause for busy time when several requests start at the same moment
  after it: from Linux 6.10 on `blk` leaves that out where the other counters of
  the disk show it. It can still be too low while several partitions of a disk
  are in use at a time, and too high after such a pause, and intp says so when
  it starts.
- On Linux 4.17 to 4.20 `blk` without eBPF read up to 99 % for a disk that was
  hardly busy, when it had no I/O scheduler and the requests went to a
  partition. It now goes by the partitions, and intp says when it starts that
  the time is not reliable on Linux before 5.0.
- The `sysfs` backend of `blk` reads the busy time of the disk. It read the
  number of requests in flight, so it was near 0.
- `mbw` and `llcocc` for the whole host count what runs in every resctrl
  control group (`mbw` only where it comes from resctrl). They counted the
  default one, and `mbw` read too low when another program removed a
  monitoring group.
- When a second intp starts for a target that another one measures, or for a
  part of it, the first one stays right. The second one took its threads:
  `mbw` of the first one read about 0 for a process, and for a cgroup each of
  the two read a part. `llcocc` read too little. Now the second one says that
  another intp has them, and has no `mbw` and no `llcocc` until that one has
  ended. An intp in a container no longer removes or shares the resctrl groups
  of the others, unless the other one is an older version.
- `mbw` and `llcocc` have no value for a sample in which intp sees that a thread
  of the target was not in its resctrl group all the time: when another
  tool took it, when the kernel refuses it, when it entered the cgroup or
  left it, when its parent started it while intp put that one into the
  group, or when threads start and end faster than intp can look. They
  left out what it did, for a process target until the end, or counted what
  it did after it had left. METRICS says what intp cannot see.
- `mbw` from resctrl has no value for the sample in which an L3 cache gets
  its first count, loses it or has one again, as on AMD when the target moves
  to other cores. The first value after that could be 99 %, or much too low.
- `mbw` of the whole host, where it comes from resctrl, is unavailable while
  the kernel has no counter for one of the groups. It left that group out. On
  AMD without assigned counters, as before Zen 5 or on an older kernel, nothing
  tells this, so there it is unavailable while a control group other than the
  default one has monitoring groups.
- `netp` without eBPF, and of `--target-vm`, reads the interfaces of the
  network namespace of intp. After `nsenter -n`, or in a container with the
  `/sys` of the host, it read those of another namespace.
- `nets` compares each interface on its own, and has no value for a sample in
  which a softirq counter started over. It read 0 or too high then, and when
  an interface went away.
- `cpu`, `steal`, `schedlat` and `psp` have no value for a sample in which a
  process, a thread or the clock could not be read. What was missing there
  came back in the next one as if it were new, or the value was 0. This
  includes a process that `/proc` hides from intp once it runs.
- `psi_mem` and `psi_io` of a cgroup whose path is longer than 280
  characters, such as that of a pod in a cluster whose nodes are containers,
  are those of the cgroup. They were those of the whole host, and `schedthr`
  was missing.
- `schedlat` and `psp` leave out what a thread did before it joined the
  target. From `/proc`, which is also the default for a process target, they
  have no value while the target has 16384 threads or more. They were those of
  the first 16384. Nor have they one for a sample in which a thread of the
  target ended, joined or left, since `/proc` keeps nothing of what it did
  last. At an interval of 1 s they read about a quarter of the right value with
  threads that live for 0.5 s, and a tenth to less than a hundredth of it with
  5 ms.
- `schedlat` and `psp` without eBPF count the threads of a cgroup that was
  empty when intp started. `psp` was unavailable to the end of the run, and
  `schedlat` came from PSI.
- `netp` of a cgroup with eBPF leaves out loopback traffic, as that of the
  whole host does.
- `nets` of a cgroup with eBPF, which is a part of that of the host by the
  bytes, counts loopback traffic. It read 0 for a cgroup that had no other, and
  up to the value of the whole host once a packet came in elsewhere. It is
  also a part of all the time that the host spent on packets, not of 100 %,
  where that takes more than one CPU.
- intp refuses a target while `/proc` is that of another PID namespace, as
  after `unshare --pid` without `--mount-proc` (`-EREMOTE` from
  `intp_open()`). It measured one process for some metrics and another one,
  with the same ID, for others.
- While a cgroup has a thread of another PID namespace, which has no ID for
  intp, `psp` is unavailable without eBPF and `schedlat` is not read per
  thread. In cgroup v1 both have no value while such a thread runs. They left
  those threads out.
- When the BPF programs could not be loaded, as without memory or descriptors,
  the next `intp_open()` of the same process tries again. They stayed out until
  the process ended.
- `--portable-metrics` and plugins work with every core metric disabled, and
  without any metric that can be measured intp says so, also with `--serve`.
  It ended with `No such device`, and `--serve` served no metric.
- `--print-schema` gives the right reasons under `rejected` after
  `--force-backend`, which can be given 64 times. intp called the 17th one a
  bad spec.
- A plugin is loaded only if the ABI version is within its range. intp did
  not look at `abi_max`.
- `--serve` says that it serves once it answers, and why when it cannot, as
  when the port is taken. It ends at the first SIGINT or SIGTERM; one that
  came right after the start could be lost.
- When intp cannot write its output, as on a full disk, it says so and ends
  with exit status 1. It lost the samples without a word and ended with 0.
- The JSON and Prometheus outputs are valid whatever a path or a plugin
  has in its text: U+FFFD stands for a byte that is not UTF-8, and `_` for
  what the name of a Prometheus metric cannot have. An infinite value of a
  plugin does not break the JSON either.
- intp does not open a plugin whose file has a name given to
  `--disable-plugin`. It left the plugin out, but only after opening it, which
  runs its constructors.

## [0.11.0] — 2026-12-23

The first release meant for Debian. The build no longer reads the
running kernel, and the Debian packages drop what only the PPA needed.
A load test of each component and a review of the code found readings that
were wrong without a warning. They are corrected, and the first entries
under Fixed say which: do not compare those with earlier releases. The pin
stays at across-intp `v0.2.6`. Like every release it is gated on the RDT
host (`tests/regression/run-remote-gate.sh`) before it is tagged.

### Added

- `-Dvmlinux_h` selects the kernel types the BPF objects compile
  against: `auto`, `host` or a path. `meson setup` prints the choice.
- `debian/copyright` covers the code of conduct (CC-BY-4.0) and states
  the origin of the code ported from across-intp;
  `debian/upstream/metadata` cites the SBAC-PAD papers.

### Changed

- The build takes `vmlinux.h` from the distribution (Debian, Ubuntu,
  Fedora, Arch, Alpine), else from the checked-in copy, and no longer
  from the running kernel, so the BPF object does not depend on the
  kernel that the build host runs. An architecture without a header builds
  the pure-C engine under `with_ebpf=auto` instead of failing.
- The BPF objects compile without warnings against the `vmlinux.h` of
  newer kernels (`-fms-extensions`). The BPF instructions do not change.
- `packaging/debian/` targets Debian unstable: `linux-bpf-dev` for the
  kernel types, eBPF on amd64, arm64, ppc64el, riscv64 and s390x, and
  the pure-C engine on loong64. The 32-bit architectures are left out:
  the code keeps byte rates in a `long`. The PPA stays at 0.10.2.
- `debian/changelog` starts at 0.11.0-1, the first version for Debian,
  and closes the ITP (Debian bug 1158791). The entries of the PPA
  versions stay in the tag `v0.10.2`.
- `libintp-dev` is no longer `Multi-Arch: same`: its `version.h` says
  whether the build has eBPF, which depends on the architecture.
- The package `intp` recommends `dmidecode`, which gives the memory speed
  for the ceiling of `mbw`. Without it intp takes DDR4 2400 MT/s and says so.
- The package description lists the fifteen metrics. README, METRICS and
  PLUGINS say that `membw_est` needs a virtual PMU inside a guest.
- `LICENSE` names 2026, the year of the first intp code. README credits
  the author of the logo, and the source tarballs leave the images out.
- README and `CITATION.cff` give the version DOI of 0.10.2,
  10.5281/zenodo.25247177. The DOI of 0.10.1 stays listed. The main DOI of
  `CITATION.cff` is now the one of all releases.
- METRICS explains two effects that a load test showed: `llcocc` can leave
  out data that was in the L3 before intp started, and `membw_est` reads
  low while another profiler counts the same events. PLUGINS says that
  `membw_est` counts demand reads only, except in a KVM guest.
- INTEGRATIONS separates what works today from what is planned.
- `intp-doc` leaves out the building and packaging guides.

### Removed

- `intp-plugin-bpftrace` from the Debian packages: the plugin is still a
  stub. `-Dwith_bpftrace=true` builds it.
- The transitional package `libintp1`, needed only by the PPA. If it or
  the plugin package is installed from the PPA, `apt upgrade` keeps intp
  at 0.10.2; `sudo apt install intp` removes them and upgrades.

### Fixed

- `llcmr` and `membw_est` count every thread of a process target (`-p`,
  `--pids`, `--comm`). They counted the main thread and what it created
  after intp started, so a server whose worker threads were already
  running could read 0. The same happened to a cgroup read without root.
- With eBPF, for a process target and for any target inside a virtual
  machine, intp no longer opens cache counters that no metric reads. They
  made the kernel count in turns, and `membw_est` read 34 % low on a 2x Xeon
  Silver 4514Y host.
- `llcocc` divides by the size of every last-level cache, and the sockets
  are counted from `/sys`. On a host with more than about ten CPUs that
  numbers those of one socket first, intp saw a single socket, so `llcocc`
  read double and the `mbw` ceiling could be half. On AMD EPYC it counted
  one L3 per socket. The new count is tested on simulated `/sys` trees, not
  on such hosts.
- When eBPF does not serve it, and for `--target-vm`, `netp` takes the
  difference of each interface on its own. When one went away or came back,
  as at the stop of a container, `netp` read 99 % for one sample. It also
  read too high after samples in which its counters could not be read.
- `netp` of `--target-vm` is unavailable while the counters of the tap cannot
  be read. It read 0 or, without eBPF, the traffic of the host when that was
  so at the start.
- When eBPF does not serve it, as by default for every process target,
  `netp` of a target in network namespaces of its own adds up all of them,
  as they are at each sample. It read the one of the first process, and
  nothing after that process had ended. It read the traffic of the host when
  that namespace had only `lo` or, without root, when the process belonged
  to another user. `--iface` now gives the link speed there too, and for
  `--target-vm` without eBPF; both used the interface of the default route.
- `cpu` no longer reads 100 % for one sample when the cgroup is created
  again, as at the restart of a service, nor 0 when one process of a list
  ends.
- The cache counters open on every online CPU, or their backend is not
  used. With some of them missing, `llcmr` was wrong without a warning.
- The first sample covers one interval. It read up to 6 % high for a process
  with many threads, and more in a program that took its first sample long
  after `intp_open()`.
- The `diskstats` backend of `blk`, the `procfs` and `cgroup` backends of
  `netp` and the fallback of `nets` read every disk and network interface.
  They stopped after 64 lines of `/proc/diskstats`, which lists loop devices
  and partitions too, or 32 interfaces. Without `--disk`, `blk` still
  leaves out disks such as `rbd0` and `nbd0` when eBPF does not serve it.
  METRICS now says so. For a partition in `--disk`, `blk` of a cgroup uses
  the ceiling of its disk; it took 500 MB/s for any SATA or SAS disk.
- `mbw` and `llcocc` of a cgroup count all its threads and no others. They
  also counted what a member had started and had moved to another cgroup, so
  `system.slice` included the login sessions of `sshd`, and they left out
  the threads after the first 8192. On newer kernels they could count intp
  itself, when threads of the cgroup ended. Of several large process trees
  in `--pids` or `--comm` they left out a part.
- `mbw` and `llcocc` do not use resctrl, and say so, for a target that has
  a thread in a control group of its own (cache or memory bandwidth
  allocation). The kernel does not let it join the group of intp, and they
  read 0. `mbw` is then unavailable and `llcocc` is the `llcmr` proxy.
- A target that does not exist is an error with exit status 1, and
  `intp_open()` says which with `-ESRCH`, `-ENOENT` or `-ENODEV`. intp
  measured the whole host instead, or read 0. The same goes for a `--comm`
  without a match, `--iface`, which also takes an alternative name of up to
  15 characters, and `--disk`, which also takes `/dev/NAME`. A missing
  process of a `--pids` list is left out with a message.
- A process that `/proc` hides from the user (`hidepid`) is an error too,
  `-EACCES` in `intp_open()`. Its `cpu` read 0.
- Values that are not numbers (`10G` was read as 10), bad items in
  `--pids`, arguments that are not options and `--tap-iface` without
  `--target-vm` are usage errors. So `intp -p $(pgrep -f app)` fails when
  there are several processes; use `--pids "$(pgrep -d, -f app)"`.
- `--pids` and `--comm` take up to 4096 processes. They took the first 256
  and left out the others without a message. A process named twice, or by
  the ID of a thread, counts once.
- `--pids` and `--comm` give the target as `pid` in JSONL, Prometheus and
  OTLP, with the PID when it is a single process. They gave `system`.
- intp raises its limit of open files as far as the system allows, because
  a process with hundreds of threads needs several per thread, and
  `--serve` answers when more than 1024 are open. `intp.h` says what a
  program that uses `libintp` needs. The library closes each cache counter
  once; the second close could hit a file of another thread.
- `--print-schema` gives the scope of `mbw`, `llcocc`, `llcmr` and the
  `cgroup` backend of `netp` as that of the target, and no longer calls
  itself a JSON Schema.
- The OTLP output reports an answer that is not a success (HTTP 2xx), and
  `OTEL_RESOURCE_ATTRIBUTES` replaces a value that intp also sets, such as
  `service.name`. It sent both.
- `pkg-config --cflags intp` works for an installation in any prefix.
- The BPF object inside `libintp` no longer records the path of the
  build directory.
- `libintp-dev` depends on the development packages that `intp.pc`
  requires, so `pkg-config intp` works with it alone.
- The test suite passes under qemu-user, which has no bpf(2), so the
  package also builds in an emulated chroot.
- `intp --help` says that `--enable-plugin` loads only the named plugins;
  it said that the option forces one to load.
- The man page lists the plugin options, and the sample in the plugin
  guide compiles.
- PLUGINS, SECURITY and ADR-0004 match the plugin loader: only
  `metric_provider` plugins load, BTF and paths are the requirements it
  checks, and it trusts only certain directories.
- BUILDING lists packages that Debian has and leaves out protobuf, gRPC
  and pytest, which nothing uses. The documentation writes the build
  options the way Meson takes them.
- The man page and METRICS give the privileges, scopes, units, limits and
  events that the code uses, and say which options do not reach the
  portable metrics. Each ADR that was built differently says where.

## [0.10.2] — 2026-12-15

Lets a plain `apt upgrade` complete the upgrade from the 0.2.0
placeholder, makes `intp --probe` report a missing permission as such,
and publishes the key that signs the release tags, which `debian/watch`
now verifies. The code that reads the metrics does not change, and the
pin stays at across-intp `v0.2.6`. Like every release it is gated on
the RDT host (`tests/regression/run-remote-gate.sh`) before it is
tagged.

### Added

- Zenodo archives each published GitHub release, from 0.10.1 on.
  README and `CITATION.cff` give the version DOI of 0.10.1,
  10.5281/zenodo.25218706, and the concept DOI,
  10.5281/zenodo.25218705.

- The release key, `1A99 2128 420B F440 F9A5  EDDA C634 7426 CDE6 5FE1`,
  as `packaging/debian/upstream/signing-key.asc`, with a "Verifying
  releases" section in SECURITY.md. `debian/watch` verifies the newest
  tag against it (`pgpmode=gittag`). SECURITY.md named an earlier key
  as the one that signs the PPA uploads; it signed only
  `v0.10.0-beta2`.

- `libintp1` as an empty transitional package that depends on
  `libintp0`. The 0.2.0 placeholder published the library under that
  name, and upgrading from it needed a removal, which a plain
  `apt upgrade` never does, so `intp` stayed at the placeholder. With
  the transitional package `apt upgrade` completes the upgrade and
  `apt autoremove` drops the package afterwards. `apt-get upgrade`
  installs no new package and still keeps `intp` back.

### Fixed

- `intp --probe` and `intp_probe_ebpf()` name a missing permission as
  such. An unprivileged caller on a current kernel was told that the
  kernel lacks BPF program support (exit code 2): libbpf's feature
  probe answers "unsupported" for a load the kernel refused with
  `EPERM`. The probe now repeats the load and reads its errno, so that
  caller gets `INTP_PROBE_NOT_PERMITTED` (exit code 3), as the header
  documents. Found by the install test of the 0.10.1 packages in
  unprivileged containers.

## [0.10.1] — 2026-12-14

Fixes the LLC readings inside a KVM guest and the `llcocc` miss-ratio
proxy. Both were found when gate step 9 ran in a guest for the first time,
after 0.10.0 (ADR-0019). Readings on bare metal with resctrl do not
change. The release gate checks that the host is idle before it
measures, its cleanup removes leaked monitoring groups again, and its
ctxsw amplification test no longer fails on an ssh login during the
measurement (ADR-0020). Like every release it is gated on the RDT host
(`tests/regression/run-remote-gate.sh`) before it is tagged.

### Added

- The release gate (`tests/regression/run-remote-gate.sh`) checks in
  step 1 that the host is idle. It samples busy cores, the three
  busiest processes and the utilization of the disk under the remote
  scratch directory for 2 s, prints them, and stops past 0.5 busy
  cores or 5 % disk (`INTP_GATE_IDLE_MAX_CORES`,
  `INTP_GATE_IDLE_MAX_DISK`; `INTP_GATE_IDLE_WARN_ONLY=1` reports and
  carries on). Background load inflates the system-wide totals of
  step 6 and failed it falsely. Steps 3–6 repeat the check and first
  wait up to `INTP_GATE_IDLE_WAIT` seconds (120) for leftover load to
  settle.

### Fixed

- The `llcocc` proxy (`proxy_from_miss_ratio`, used where resctrl is
  unavailable) repeats the `llcmr` value of the same sample. It read
  the `llcmr` counters a second time and consumed their deltas, so it
  measured only the microseconds since `llcmr` had read them. The
  defect came from across-intp v2 and v2.1. Discard proxy values from
  earlier releases (ADR-0019).
- Inside a KVM guest with a vPMU, `--engine=auto` reads `llcmr` from a
  counting backend (`perf_hwcache` or `cgroup`). The eBPF backend
  counts one overflow per 100 000 architectural cache events per CPU
  there, so an idle 8-vCPU guest read 0 in every 1 s sample
  (ADR-0019). `--engine=ebpf` keeps it.
- The eBPF `llcmr` reports its `event_family` in `--print-schema` and,
  on the guest's architectural events, status `degraded` with the note
  `arch_cache_refs`, as the stable backends do. Without the family the
  `llcocc` proxy refused to start, and `llcocc` read unavailable.
- The release gate creates the remote scratch directory and stops
  with a clear message when it cannot be created or written. When the
  default `/root/intp-gate` did not exist, the rsync of step 2 failed
  with rc 11.
- The release gate's cleanup removes leaked `intp_v2_*` monitoring
  groups again: its `pkill` pattern matched the cleanup's own remote
  shell and ended it before the groups were removed.
- The live ctxsw amplification test (release gate step 3) failed at
  1.21-1.33 on an idle 64-CPU host whenever its profiler window held
  one ssh login more than its baseline window. It now compares the
  median of 1 s `vmstat` samples with the profiler against a baseline
  split before and after it, under one stress-ng run whose reference
  load adds a switch pair paced at 500 Hz (`SWITCH_FREQ`; 0 restores
  the paper's load). The limit stays 1.10 (ADR-0020). across-intp v3.2
  and v3.3 carry the same test (D30).

### Changed

- Synced with across-intp `v0.2.6` (`e4b0e4cce1b2`, ADR-0019). It ports
  the `llcocc` proxy fix to v2 and v2.1 (D29) and this release's ctxsw
  amplification test to v3.2 and v3.3 (D30); v3.3's code is unchanged
  since `v0.2.4`.
- Gate step 9 fails when `--engine=auto` picks the eBPF `llcmr` in a
  guest or when the proxy differs from `llcmr`, and it can pipe in a
  binary built for the guest (`INTP_GUEST_BIN`, `INTP_GUEST_ENV`) when
  the guest image has no compiler.

## [0.10.0] — 2026-12-14

First release of 0.10.0, and the first with the measurement engines on
the main PPA (`ppa:norohim/intp`), for Ubuntu 22.04, 24.04 and 26.04 on
amd64 and arm64. On top of 0.10.0-beta1 and 0.10.0-beta2 it carries the
fixes found while gating it on a 2x Xeon Silver 4514Y host (Emerald
Rapids, DDR5, kernel 7.3.8) and the re-syncs with across-intp `v0.2.3`
(ADR-0017) and `v0.2.4` (ADR-0018).
Like every release it is gated on the RDT host
(`tests/regression/run-remote-gate.sh`) before it is tagged.

### Added

- Measurement guidance for tenants. A new METRICS.md section,
  "Comparing tenants: filesystem and swap", explains how the filesystem
  under a tenant's files, the engine's swap limit and the kubelet's OOM
  policy change `blk` and `mbw` more than the deployment does, and what
  to read before comparing tenants (across-intp C43 and C44). The `mbw`
  entry notes that MBM does not count memory traffic of the Data
  Streaming Accelerator (across-intp D28). intp(1) gains a CAVEATS
  section that points there, and SYNC.md lists the upstream guidance.

### Fixed

- Per-cgroup `blk` on the eBPF engine: service time is charged to the
  request's owner cgroup (`bio->bi_blkg`), read when the request is
  issued, instead of to the task current at completion. Completion runs
  in interrupt context, so writeback and any completion landing away
  from the submitter were lost or charged to a bystander: on a SAS RAID
  controller under buffered writes a cgroup that kept the disk 95 % busy
  read 1.4 %. The owner decides alone when the target has its own io
  controller (`io` in its `cgroup.controllers`). Otherwise (a systemd
  slice without `IOAccounting`), and for requests without a bio, the
  submitting task decides, stamped at `block_rq_insert`: the task that
  issues a request runs the hardware queue, which under an I/O scheduler
  is often another cgroup's task or a kblockd worker. Under `--exact`,
  requests submitted from a descendant are no longer charged to the
  leaf. Requests are keyed by pointer from insert to completion
  (`tp_btf`); the writeback byte top-up on `block_bio_complete` is gone.
  `--print-schema` reports the rule in use as `attribution`
  (ADR-0015). across-intp v0.2.3 ported the same rule into v3.3, so
  `--engine=ebpf` reproduces v3.3 at the new pin, but not v3.3 of
  v0.2.2 and earlier, for per-cgroup `blk` (ADR-0017).
- `mbw` on multi-socket hosts: the uncore backend opened each IMC PMU on
  CPU 0 only and so counted the first socket alone; it now opens every
  CPU of the PMU's cpumask. Free-running IMC pseudo PMUs are skipped.
- `mbw` through the uncore IMC backend on Intel servers newer than
  Skylake-SP: it used the Skylake-SP CAS_COUNT encoding (event 0x04,
  umask 0x03/0x0c) everywhere. On Sapphire Rapids and Emerald Rapids
  that counts one of the two DDR5 sub-channels, so `mbw` read half the
  traffic (0.40 where resctrl MBM read 0.79 on a two-socket Xeon Silver
  4514Y). On Granite Rapids and Sierra Forest event 0x04 is not
  CAS_COUNT at all. On Ice Lake-SP and Snow Ridge the two umasks
  together cover reads only, so writes were never counted; `mbw` there
  now rises by the write share. The events and bytes per count now come
  from the kernel's `cas_count_read`/`cas_count_write` sysfs aliases,
  or the per-sub-channel `cas_count_{read,write}_sch{0,1}` aliases on
  Granite Rapids and Sierra Forest. The fixed encoding is used only when
  the PMU has no `cas_count` alias at all, with a stderr line and the
  note `imc_fixed_encoding`. Incomplete or unknown aliases reject the
  backend, so `mbw` falls through to resctrl MBM. `--print-schema`
  reports `event_encoding` under `mbw` (ADR-0016).
- The `mbw` ceiling counts the populated memory channels of every
  socket (EDAC, else dmidecode DIMMs capped at the uncore_imc boxes),
  not the uncore_imc PMUs. On a two-socket host with 2 of 8 channels
  populated per socket the PMU count gave twice the host's peak, and
  free-running PMUs, where the kernel exposes them, inflated it
  further. `ceiling_source` now reads e.g. "4 memory channels
  (dmidecode: 4 DIMMs) x 4400 MT/s (dmidecode) x 8 B". A fully
  populated single-socket host changes too: earlier releases counted
  every `uncore_imc_*` entry, including the four
  `uncore_imc_free_running_*` PMUs of Sapphire Rapids and Emerald
  Rapids (same uncore driver), so on the Xeon Gold 5412U host (Sapphire
  Rapids) of the published results (8 channels) they detected
  12 x 4400 MT/s x 8 B = 422.4 GB/s. The ceiling there drops to
  281.6 GB/s, and `mbw` reads 1.5 times higher. The published results
  were measured with across-intp, not with intp.
- System-wide `llcmr` and portable `membw_est` (`perf_hwcache` and
  `perf_raw` backends): without a PID or cgroup target the LL-cache
  events were opened on CPU 0 only, so they counted what ran on CPU 0
  and missed every other CPU; the `llcocc` proxy, which reuses `llcmr`,
  inherited the same blind spot. They now open one event pair per
  online CPU (`/sys/devices/system/cpu/online`) and sum them. Per-PID
  and cgroup targets were not affected, and neither were the eBPF
  backends, which already opened every CPU. The defect came from
  across-intp v2.1 `perfev.c`.

- `cpu` under `--engine=auto` no longer uses the eBPF backend outside a
  KVM guest either: it credits on-CPU time only when a task is switched
  out, so a CPU-bound task that is rarely switched out was
  under-counted, and a thread already on a CPU when the program
  attached was not counted until its next switch. On kernel 7.3 with
  lazy preemption, four busy workers on four CPUs read 26 % instead of
  100 %, and four threads already spinning read 0 %. cgroup targets now
  read `cpu.stat` and system-wide targets `/proc/stat`, which account
  the runtime still in progress; `--engine=ebpf` or
  `--force-backend cpu:ebpf_sched` keep the eBPF reading. The defect
  came from across-intp v3.3.

- The eBPF `cpu` backend (`ebpf_sched`) now sums `sched_stat_runtime`,
  which the kernel fires in `update_curr()` where it adds to the task's
  runtime and to its cgroup's `cpu.stat`, instead of closing on-CPU
  intervals at `sched_switch`. Time still being run is counted, so
  `--engine=ebpf` no longer under-counts rarely switched-out tasks or
  threads already running at start. Same change as across-intp v3.3,
  where it is fixed in the same pass; `--engine=auto` still prefers
  `cpu.stat` and `/proc/stat`, which need no BPF program.
- The `netp` denominator, the speed of the "default" interface, came
  from the first interface that was up in `/sys/class/net` readdir
  order, which the kernel sets and which is neither alphabetical nor
  the route: on a host with a k3s bridge it could be the 10 Gbit/s
  `cni0` rather than the 1 GbE NIC, so `netp` read ten times low. It is
  now the interface of the IPv4 default route with the lowest metric;
  without one, the first physical interface that is up, by name.
  `--iface` still overrides it, and `--list-backends` prints the
  interface and its speed. The defect came from across-intp v2.1 and
  v3.3.
- `mbw` and `llcocc` of a cgroup target missed tasks that entered the
  cgroup after the first five samples. A task forked inside the
  monitoring group inherits its RMID, but one that enters from outside
  (an exec into a container, a shell that writes `cgroup.procs`) does
  not, and the rescan that adds such tasks ran only every fifth call.
  On a query loop whose processes lived 1.4 s, across-intp v2.1 and
  v3.3, which share the cadence, read `mbw` as 0.5 GB/s while the
  LL-cache demand misses of the same cgroup alone came to 1.6 GB/s. Every sample now writes to the group the TIDs of the cgroup
  subtree that it does not hold yet. The cadence came from across-intp
  v2.1 and v3.3.

- The SBAC-PAD 2026 citation in README, CITATION.cff and intp(1) gives
  the published pages, 55-65 (0.10.0-beta2 cited wrong ones), and the
  DOI 10.1109/SBAC-PAD70266.2026.00014; README adds a BibTeX entry.
- The V3 context-switch amplification quoted in an `intp_agg.bpf.c`
  comment and in the messages of
  `tests/regression/test-no-ctxsw-amplification.sh` is the published
  194-416x (SBAC-PAD 2026 §V-B), not the stale 188-390x that
  across-intp corrected in its D14. The test's 1.10 threshold is
  unchanged.
- Installed documentation paths: the intp-plugin-bpftrace description
  points to `/usr/share/doc/intp/PLUGINS.md.gz`, where the intp-doc
  package installs it, and docs/BUILDING.md lists what `meson install`
  installs (no docs tree and no `intp-collector.8` man page; the
  plugins directory only with `-Dwith_bpftrace=true`).

### Changed

- Synced with across-intp `v0.2.4` (`a45ebefa291a`, ADR-0018), after
  `v0.2.3` (`e0cb443acfa6`, ADR-0017) and `v0.2.2` (`a1aad1a7277e`,
  ADR-0014). v0.2.3 carries the IMC encoding, every-socket uncore,
  populated-channel ceiling and eBPF `blk` fixes above, ported from
  intp, so per-cgroup eBPF `blk` (ADR-0015) and the IMC encoding
  (ADR-0016) are no longer divergences. v0.2.4 carries the LL-cache,
  `netp` interface and resctrl rescan fixes above, ported from intp,
  and the eBPF `cpu` fix, which intp took from it; its v3.3 also
  divides `llcocc` by the L3 of every socket, as intp does. The two
  repositories are now kept in mutual sync: a fix made in one is
  ported to the other (SYNC.md).

## [0.10.0-beta2] — 2026-11-24

Second beta of 0.10.0: the backend engines and portable eBPF backends of
the across-intp `v0.2.1` sync (ADR-0013) and the opt-in cgroup cpu
normalization of across-intp `v0.2.2` (C40; ADR-0014), for Ubuntu 22.04,
24.04 and 26.04 on amd64 and arm64. **Not validated on the RDT
testbed**: like 0.10.0-beta1 it skips the release gate
(`tests/regression/run-remote-gate.sh`) and is published to
`ppa:norohim/intp-staging` only.

### Added

- **`--engine auto|stable|ebpf`.** Restricts every backend chain to one
  lineage, so one intp build reproduces across-intp v2.1
  (`stable`, alias `c`) or v3.3 (`ebpf`, alias `v3.3`) end to end;
  `auto` keeps the hybrid default. `--engine=ebpf` refuses to sample
  when eBPF cannot load (ADR-0013).
- **eBPF backends for the portable metrics.** `schedlat`, `psp` and
  `idle_preempt` read the v3.3 counters the eBPF loader already
  collected, and `membw_est` gains an eBPF fallback after the perf
  backends. `idle_preempt` now has a value on eBPF hosts instead of
  always reading unavailable.
- `--force-backend` accepts portable metrics (`schedlat:schedstat_pid`)
  and overrides `--engine` for that metric.
- `--list-backends` shows each candidate's lineage and rejection
  reason, and the portable chains; `--print-schema` reports the engine
  and each portable metric's backend.
- **`--cpu-norm online|cgroup`.** Opt-in divisor for the cpu metric
  of a cgroup target: `cgroup` divides on-CPU time by the CPUs the
  cgroup may use (`cpuset.cpus.effective`, capped by the tightest
  `cpu.max` on the path or an ancestor) instead of all online CPUs,
  so a pinned container and a guest of the same size report on the
  same scale. The default stays `online`. `--print-schema` reports
  the basis (`normalization`, `normalization_cpus`) under the cpu
  metric. Same algorithm as across-intp v2.1/v3.3 `--cpu-norm`
  (v0.2.2, C40; ADR-0014).

### Fixed

- **Per-PID targets on eBPF hosts.** `-p`, `--pids` and `--comm` runs
  reported host-wide `cpu`, `llcmr` and `netp` under a `pid` target,
  because the eBPF backends, which have no per-PID scope, won
  selection. The per-PID backends are now used.
- **Portable `schedlat` and `psp` on multi-threaded targets.** They read
  only each process's leader thread, so a workload whose leader sleeps
  read 0, and an exiting task zeroed the whole interval. They now keep
  a baseline per thread, as across-intp v0.2.1 (C38) does, and report
  `degraded` with note `tid_cap` past 16384 threads.
- **Tests.** `cli/degradation-no-resctrl` failed as root, where the
  uncore memory-controller counters serve `mbw`; it now pins `mbw` to
  its RDT backend. `xval.sh` no longer compares against v3.3 without a
  cgroup target (v3.3 reads 0 system-wide), pins the disk ceiling for
  v2.1 as for intp, and adds the `--engine` arms and the
  lineage-matched pairs.

- **Release workflow.** Tag builds failed before producing anything:
  the binary jobs asked apt for the virtual `bpftool` package
  (Ubuntu 24.04), and the source-tarball job lacked libmicrohttpd for
  `meson setup`. Releases are now created as drafts for the maintainer
  to sign and publish, and an existing tag can be rebuilt with
  `workflow_dispatch`.
- **Repository metadata.** CODEOWNERS and MAINTAINERS name the
  maintainer's actual GitHub account; links use the organization's
  current name (`GGRV-PUCRS`) instead of relying on rename redirects;
  the LICENSE copyright line names the author, as `debian/copyright`
  already did.
- **Kernel-compatibility issue form.** Its description was not valid
  YAML, so GitHub could not offer the form.

### Changed

- Synced with across-intp `v0.2.2` (`a1aad1a7277e`, ADR-0014), after `v0.2.1`
  (`a214643cb1be`, ADR-0013).
- Under the default engine, the eBPF `cpu`, `llcmr` and `netp` backends
  step aside for per-PID targets, and the eBPF `cpu` backend inside a
  KVM guest, with the reason shown in `--print-schema`.
- Contributions no longer require a DCO sign-off (`git commit -s`):
  no commit had one and nothing checked it. Opening a pull request
  accepts the MIT license, as `CONTRIBUTING.md` now says.
- The code of conduct is `CODE_OF_CONDUCT.md`, with enforcement
  contacts; `SECURITY.md` lists the maintainer's addresses and key.
- README and ROADMAP describe the repository as it is now, and the
  README install example points at the staging PPA until 0.10.0 is
  released.
- GitHub Actions moved to their Node 24 releases; Dependabot keeps
  them current.
- The SBAC-PAD 2026 paper is published: README,
  CITATION.cff and intp(1) cite it with pages instead of "to appear";
  the manpage links across-intp under the organization's current name.

## [0.10.0-beta1] — 2026-11-18

Beta of 0.10.0, re-synced with across-intp `v0.2.0` (commit
`24f26e5a5df1`; ADR-0012), for Ubuntu 22.04, 24.04 and 26.04 on amd64
and arm64. **Not validated on the RDT testbed**: this beta skips the
release gate (`tests/regression/run-remote-gate.sh`) and is published
to `ppa:norohim/intp-staging` only. 0.10.0 follows, unchanged in
scope, once the gate passes, and is the first release on
`ppa:norohim/intp`. The research repository is now named across-intp
throughout (formerly intp-comparison).

### Fixed

- **noble source package.** noble has no real `bpftool` package (the
  name is virtual and its providers ship at most a wrapper), so a PPA
  builder resolving only the first Build-Depends alternative stopped
  at configure. The noble variant takes bpftool from
  `linux-tools-generic`.
- **clang builds with newer bpftool.** Skeletons from bpftool in
  linux-tools 6.8.0-149 tripped `-Wcast-align` under `-Werror`; the
  warning is silenced around the generated header only.
- **Container targets with nested cgroups.** Cgroup and VM targets are
  resolved over the whole cgroup subtree. A container whose top cgroup
  holds no processes (Incus `.lxc`, systemd `init.scope`) left the PID
  set empty: `llcmr` counted system-wide, `cpu` read unavailable, and
  resctrl enrolled nothing.

### Added

- `--print-schema` reports the `llcmr` `event_family` (`ll_read`,
  `vendor_raw`, `arch_cache_refs`) and the `mbw` normalization
  ceiling with its source (`ceiling_bps`, `ceiling_source`,
  `ceiling_fallback`); the capability report shows the same source.
- `packaging/make-source-package.sh --series`: one source package per
  Ubuntu series from a single orig tarball, versioned
  `<v>~ppaN~ubuntuYY.MM.1`, with a jammy variant that builds without
  eBPF.
- `packaging/check-series-build.sh` and the `ppa-rehearsal` workflow:
  every series x architecture PPA build rehearsed in a container, with
  first-alternative Build-Depends and no host BTF, before an upload.
- ADR-0012 (pinned re-sync), portable-metrics caveats in PLUGINS.md,
  claim classes and a KVM-guest availability table in METRICS.md.

- **Plugin loader** (ADR-0004): `--plugin-dir` / `--enable-plugin` /
  `--disable-plugin` load metric-provider plugins via dlopen, with a
  directory trust model (root- or owner-owned, never world-writable),
  ABI/kind/requirements validation before any plugin code runs, an optional
  self-test gate, and a guard refusing any plugin that publishes a frozen
  `system.interference.*` metric. Real `intp_plugin_ctx` private storage.
- **Per-target output identity**: the JSONL sink emits the documented
  `target` object (`kind`, `pid`/`cgroup`), and both Prometheus renderers
  (`--serve` and `--format prometheus`) attach `{instance,target_kind,
  cgroup,pid}` labels, so a multi-tenant scraper can attribute each series.
- **OTLP/HTTP+JSON metrics exporter** (`--format otlp`, ADR-0011): built
  with `-Dwith_otel=true`, streams to an OpenTelemetry collector over
  libcurl, with resource attributes (`host.name`, `intp.target.*`, plus
  `OTEL_RESOURCE_ATTRIBUTES`). libcurl is contained to the CLI binary,
  never `libintp.so`.
- Hardened example systemd unit + `sysusers.d` service account.
- Tests: JSONL and Prometheus golden tests, the serve-URI parser, the
  OTLP-JSON serializer, and a plugin-load integration test.

### Changed

- In a KVM guest, `llcmr` on the architectural cache-references/misses
  fallback reports status `degraded` with the note `arch_cache_refs`
  instead of `ok`: it is not comparable with a host LL-read value.
- `mbw` readings normalized against a guessed ceiling (no uncore_imc
  PMU, or no dmidecode speed) carry the note `ceiling_fallback`, and
  dmidecode's older `Configured Clock Speed` label is accepted. Where
  dmidecode was unavailable, percentages can differ from 0.9.0's.
- `libintp0` Breaks/Replaces `libintp1 (<< 0.10.0~)`, the binary
  package the PPA placeholder shipped with the same library paths.
- `--serve` binds **127.0.0.1 by default** (was 0.0.0.0); pass an explicit
  host in the URI (e.g. `prometheus://0.0.0.0:9100`) to expose it. The
  Prometheus render buffer grows on demand instead of failing a scrape,
  INT64/UINT64 metrics are exported (no longer dropped), and every metric
  carries `# HELP`/`# TYPE` with complete unit suffixes.
- `-v/--verbose` is wired (libbpf print level + perf-path warnings);
  `--pid` validates its argument; the CLI uses `sigaction`.
- Packaging: DEP-5 `copyright` declares the GPL-2.0 vmlinux BTF dump and the
  dual-licensed BPF objects; `debian/watch` matches pre-release tags;
  `debian/control` deduped, `Standards-Version 4.7.0`, autopkgtest smoke.
- `with_otel` resolves libcurl (was: protobuf).

---

## [0.9.0] — 2026-06-12 (gated, not published)

Tagged upstream only; never uploaded to the PPA. Stamped after the release-blocking RDT-testbed gate
(steps 1–6 of `tests/regression/run-remote-gate.sh`) passed in full on
the Sapphire Rapids validation host (Xeon Gold 5412U, kernel 6.17,
full CMT/MBM): build + 16/16 default suites, live suite incl. the
ctxsw-amplification gate at **1.02** (limit 1.10), 7/7-metric smoke +
RMID crash-reap, cross-variant parity vs the frozen v2.1/v3.3 research
binaries (3/3 pairs within 15 pp, cgroup-targeted sequential
methodology), and per-cgroup attribution (15 PASS / 0 FAIL:
track + isolation + conservation for cpu, blk, llcmr, mbw, llcocc).

### Fixed (since 0.9.0-rc1)

- **Per-cgroup `mbw` now isolates.** Two defects found by the gate
  against kernel ground truth: (1) the uncore memory-controller PMUs
  (Intel IMC / AMD DF / ARM CMN) count total socket DRAM traffic and
  were selected even for cgroup/PID targets, silently reporting the
  system-wide figure as the target's mbw; they now probe-reject
  non-system targets so resctrl mbm (per-RMID) wins. (2) mbw and
  llcocc each created their own resctrl mon_group and contended for
  the target's single RMID (the loser read 0); they now share one
  refcounted per-target group. On a non-RDT host, per-cgroup mbw is
  honestly unavailable rather than silently system-wide.
- `--serve` exposes live values (sampling thread + honest omission +
  `intp_scrape_staleness_seconds`) and honors the full targeting
  surface; libmicrohttpd is in the default build.
- eBPF llcmr perf attr drops `wakeup_events=1` (documented deviation
  from the frozen origin): nothing consumes the perf fd, and the
  per-overflow wakeups added ~6.7k ctxsw/s on hybrid client CPUs
  (amplification 6.8× → 1.06× on a Core 7 240H; upstream D11).
- Test/gate robustness: unit selection tests are deterministic under
  root+eBPF; the eBPF leak check counts intp's own programs and waits
  out asynchronous BPF teardown; cross-variant parity runs
  cgroup-targeted and sequential (per-cgroup resctrl monitors cannot
  run concurrently — RMID contention); attribution compares mbw on a
  single backend scale; the gate preserves its exit code through the
  cleanup trap; the checked-in `vmlinux.h` BTF fallback is actually
  tracked (a bare `.gitignore` rule had swallowed it — Launchpad
  builds would have FTBFS'd).

---

## [0.9.0-rc1] — 2026-06-10 (not published)

Stage 2 of the roadmap: the working profiler. Engines ported-and-frozen
from intp-comparison @ `2e87b30fc762` (provenance: [SYNC.md](SYNC.md)).

### Added

- **Backend registry & dispatcher** (ADR-0001): linker-section
  registration, ordered per-metric fallback chains with deterministic
  tie-breaks, probe-driven selection with recorded rejection reasons,
  absolute-deadline sampling. A metric with no usable backend is
  reported unavailable — never silently zeroed.
- **Pure-C backend set** (heir of v2.1): netp/nets/blk/mbw/llcmr/
  llcocc/cpu over procfs, sysfs, perf_event_open, and resctrl, with
  capability detection and hardware-normalizer autodetection
  (overridable via CLI flags).
- **eBPF/CO-RE backends** (heir of v3.3, ADR-0003): in-kernel counter
  aggregation (no ring buffer), per-cgroup attribution incl. the
  documented per-cgroup `nets` byte-share proxy (ADR-0006); registered
  above the pure-C chains, with clean per-program degradation and full
  fall-through on verifier rejection. BPF object byte-frozen from the
  measured v3.3 variant.
- **Output sinks** (ADR-0002): `jsonl` (primary), `tsv-legacy-v1`
  (bit-compatible with IADA / intp-comparison consumers; golden-file
  tested), `prometheus` text format. `--print-schema` now reflects the
  live selection: backend, semantic model (ADR-0010), scope, stability,
  rejection reasons.
- **CLI**: full targeting/backend-control/normalizer surface plus
  `--list-backends`; `intp(1)` manpage.
- **Experimental fences** (ADR-0008): `--target-vm` and
  `--portable-metrics` (`system.portable.*`, ADR-0009) require
  `--experimental` until their validation campaign passes.
- **resctrl RMID hygiene**: stale mon_group reaping, 75 % RMID budget
  preflight with fall-through.
- **Regression tooling**: cross-backend/cross-variant parity
  (`tests/regression/xval.sh`), host preflight, per-cgroup attribution
  validation, fidelity/overhead/correlation/sample-loss gates under
  `bench/gates/`, and the operator-run RDT testbed gate
  (`tests/regression/run-remote-gate.sh`).
- ADRs 0005–0010.

### Changed

- `intp_open`/`intp_sample`/`intp_subscribe`/`intp_print_schema` and
  the schema introspection now have real implementations (previously
  `-ENOSYS` stubs).
- Public ABI additions (pre-1.0): `INTP_TARGET_VM`, `intp_target.tap_iface`,
  `intp_options.experimental`. `INTP_TARGET_CGROUP` is no longer
  marked post-1.0.
- The seven core metrics are carried as **ratios [0,1]**
  (`INTP_UNIT_RATIO`) in the C API/JSONL/Prometheus; `tsv-legacy-v1`
  renders integer percent (ADR-0010).
- `--serve` now exposes live values: a background sampling thread
  feeds each scrape, unavailable metrics are omitted (never 0),
  `intp_metrics_implemented` counts the real core metrics, and
  `intp_scrape_staleness_seconds` ages the sample for alerting. The
  CLI defers `--serve` until after option parsing, so it honors the
  full targeting/backend-control surface.

### Deferred

- OTLP sink (post-0.9; Prometheus covers the pull path).
- dlopen plugin loader (`--plugin-dir`/`--enable-plugin` exit with a
  clear message; the portable-metrics provider is statically linked).
- Streaming transports (Unix socket / gRPC) — ADR-0005, post-1.0.

### Release gate

`v0.9.0` final is stamped only after the RDT-testbed validation
(`run-remote-gate.sh` steps 1–6: preflight, build, live suite, 7/7
smoke + RMID reaping, cross-variant parity, attribution) passes on the
reference hardware.

---

## [0.2.0-placeholder] — 2026-05-09

Published to `ppa:norohim/intp` (noble; binaries `intp`, `libintp1`,
`libintp-dev`, `intp-doc`, `intp-plugin-bpftrace`). No metrics.

### Added

- Project scaffolding under [docs/ROADMAP.md](docs/ROADMAP.md) Stage 1.5:
  governance docs (`CONTRIBUTING.md`, `GOVERNANCE.md`, `MAINTAINERS`,
  `SECURITY.md`, `code_of_conduct.txt`), local `CITATION.cff`, and this
  changelog.
- `intp_probe_ebpf()` / `intp --probe` and `intp_serve_prometheus()` /
  `intp --serve` public API, serving placeholder values.

---

## [0.1.0-placeholder2] — 2026-05-09

Published to `ppa:norohim/intp` (noble), now superseded: a re-roll of
the first placeholder with a correct orig tarball. `0.1.0~placeholder-1`
failed to build on Launchpad and its version is burned.

---

## Release history

`0.1.0-placeholder2` and `0.2.0-placeholder` were PPA placeholders
without metrics. `0.9.0-rc1` and `0.9.0` passed the RDT-testbed gate
but were never published. `0.10.0-beta1` and `0.10.0-beta2` are
staging-only betas that skip the gate; `0.10.0` is the first release on the main PPA,
and `0.10.1` fixes its LLC readings inside a KVM guest and the `llcocc` proxy.
`1.0.0` is reserved for the plugin ABI freeze, per
[docs/ROADMAP.md](docs/ROADMAP.md).
