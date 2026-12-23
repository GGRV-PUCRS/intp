# Test fixtures

This directory holds canned input data for the unit tests. So far that is
`sysfs/uncore_imc/`; see the `README.md` there.

The build harness sets `INTP_TEST_FIXTURE_DIR` to this directory's
absolute path (in the source tree), so tests can reference fixtures
by relative path:

```c
FILE *f = intp_test_fixture_open("procfs/diskstats-sapphire-rapids.txt");
```

Conventions:

- One subdirectory per data source: `procfs/`, `sysfs/`,
  `resctrl/`, `perf/`, `ebpf/`.
- File names include enough context (CPU model, kernel version,
  workload) to interpret the fixture without context: e.g.
  `diskstats-stress-ng-vm-1G-kernel6.8.txt`.
- Keep fixtures small. If a real-world capture is large, trim it to
  the relevant sections and document the trim in a header comment.
