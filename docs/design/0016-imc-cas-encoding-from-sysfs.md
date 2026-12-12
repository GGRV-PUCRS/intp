# ADR-0016 — Intel IMC CAS_COUNT encoding from the kernel's sysfs aliases

- **Status:** Accepted
- **Date:** 2026-12-11
- **Deciders:** Lead maintainer
- **Amended by:** [ADR-0017](0017-resync-across-intp-v0.2.3.md) (across-intp v0.2.3 ported this encoding into its variants; §4 no longer applies)
- **Related:** [ADR-0010](0010-metric-semantic-models.md), [ADR-0012](0012-resync-across-intp.md), [ADR-0014](0014-resync-v0.2.2-cpu-norm.md) (the pin at the time)

## Context

The `perf_uncore_imc` backend of `mbw` sums CAS_COUNT.RD and .WR over
every uncore IMC PMU and multiplies by 64 B. `perfev.c`, ported from
across-intp v2.1, hardcodes the Skylake-SP encoding: event 0x04 with
umask 0x03 (read) and 0x0c (write). Variants v0.2, v1.1, v2 and v2.1
carry the same constants. They equal the kernel's own aliases only on
SNB-EP, IVB-EP, Haswell-EP, Broadwell-EP and Skylake-SP
(`snbep_uncore_imc_events`, `hswep_uncore_imc_events` in
`arch/x86/events/intel/uncore_snbep.c`).

Ice Lake-SP and Snow Ridge (`snr_uncore_imc_events`) use event 0x04
with umask 0x0f (read) and 0x30 (write). There the fixed umasks
0x03 | 0x0c together cover the read sub-events only, so the old
"write" counter counted reads and no write was ever counted.

On Sapphire Rapids and Emerald Rapids the kernel aliases are:
`events/cas_count_read` is `event=0x05,umask=0xcf` and
`events/cas_count_write` is `event=0x05,umask=0xf0`, both scaled
`6.103515625e-5` MiB (64 B per count). DDR5 splits each channel into
two sub-channels, and the old umask counts one of them. Measured on a
two-socket Xeon Silver 4514Y (kernel 7.3.8) under
`stress-ng --stream 32` for 10 s: the kernel aliases read 113.0 GB/s,
resctrl MBM 111.3 GB/s, and intp's fixed encoding 56.5 GB/s. `mbw`
through the IMC backend read 0.40 where `resctrl_mbm` read 0.79.

Granite Rapids and Sierra Forest (`gnr_uncore_imc_events`, Linux 6.8+)
have no `cas_count_read`/`cas_count_write` at all. They expose one
alias per DDR5 sub-channel: `cas_count_read_sch0` =
`event=0x05,umask=0xcf`, `cas_count_read_sch1` = `event=0x06,umask=0xcf`,
and the `cas_count_write_sch0/1` pair with umask 0xf0. Event 0x04 is
not CAS_COUNT there. The SPR-family IMC `format/umask` is the
multi-range `config:8-15,32-55`.

## Decision

**1. Encode from the aliases.** For each `uncore_imc*` PMU (free-running
pseudo PMUs still skipped, every CPU of the cpumask still opened),
`perfev_imc_events()` reads `events/cas_count_read` and
`events/cas_count_write` (two events), or, when both are absent, the
four `events/cas_count_{read,write}_sch{0,1}` (four events, all
summed). It places each `field=value` term into the bit ranges
`format/<field>` gives (single bits, ranges and multi-range fields;
`config`, `config1` and `config2`), as `perf` does. Bytes per
count come from the alias `.scale` x `.unit`, else 64. The parser is a
pure function over a sysfs directory, tested on fake trees
(`tests/fixtures/sysfs/uncore_imc/`).

**2. Fixed encoding only when no CAS alias exists.** A PMU whose
`events/` holds no `cas_count*` entry at all gets the Skylake-SP
encoding as before. intp prints one line on stderr at init, samples
carry the note `imc_fixed_encoding`
(unless `ceiling_fallback` applies), and `--print-schema` reports
`"event_encoding": "imc_fixed_skx"` under `mbw` (`imc_sysfs_alias`
otherwise).

**3. Unusable aliases reject the backend.** An alias that is present but
malformed, an incomplete set (one of the pair, or some of the four
sub-channel aliases), `cas_count*` aliases of any other naming scheme,
or scales that disagree between the events or the PMUs make the IMC
backend's init fail with a stderr line naming the PMU. Selection then
falls through to `resctrl_mbm` instead of counting with a guessed
encoding.

**4. Sync.** This is an intentional divergence from across-intp at the
current pin, recorded in SYNC.md. Per the SYNC.md contract the fix lives
in intp; across-intp only records it, and its variants keep the
hardcoded encoding.

## Consequences

- On Sapphire Rapids and Emerald Rapids, `mbw` through
  `perf_uncore_imc` doubles to the true figure and agrees with
  `resctrl_mbm` and `perf stat -e uncore_imc/cas_count_read/`.
- On Granite Rapids and Sierra Forest the backend opens four events
  per PMU and CPU instead of two, so each IMC box needs four free
  general counters. Before, it counted event 0x04, which is not
  CAS_COUNT there.
- On Ice Lake-SP and Snow Ridge, `mbw` through `perf_uncore_imc`
  changes: it now counts writes as well as reads (umask 0x0f/0x30).
  It used to count reads only, so write-heavy loads read low.
- SNB-EP through Skylake-SP read the same events as before: their
  aliases equal the fixed encoding.
- The cross-variant parity check (`xval.sh --cross`) against v2.1 now
  differs for `mbw` on ICX and later: about 2x on SPR and EMR, by the
  write share on ICX. That is the v2.1 defect, not drift.
- Validation at this ADR: unit tests on the fixture trees (SKX, ICX,
  SPR and GNR alias layouts from Linux 6.8 `uncore_snbep.c`, plus
  missing, malformed and incomplete sets). The on-host comparison with
  resctrl MBM is run by the maintainer on the two-socket Xeon Silver
  4514Y (Emerald Rapids); ICX and GNR
  are not validated on hardware.
