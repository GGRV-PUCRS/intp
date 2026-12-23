# Integrations

How to feed `intp` data to other systems. The first part covers what
works today. The second lists what is planned; none of that is in this
repository yet.

---

## Available now

### Prometheus

`intp --serve` runs until it is stopped and answers `/metrics`. It
listens on `127.0.0.1:9100`; the URI names another address:

```bash
intp --serve                                # 127.0.0.1:9100
intp --serve=prometheus://192.0.2.10:9100   # reachable from other hosts
```

The endpoint has no authentication and no TLS. To scrape it from another
host, prefer a reverse proxy to a routable address.

[`packaging/systemd/intp-collector.service`](https://github.com/GGRV-PUCRS/intp/blob/main/packaging/systemd/intp-collector.service)
is an example unit that runs it under its own account. No package
installs it.

```yaml
# scrape config
- job_name: 'intp'
  static_configs:
    - targets: ['127.0.0.1:9100']
```

The core metrics are gauges named `intp_<metric>_ratio`. One that the
host cannot provide is left out, never exported as 0, and
`intp_metrics_implemented` counts the ones that are there. Without RDT,
`intp_llcocc_ratio` repeats `intp_llcmr_ratio`
([METRICS.md](METRICS.md#semantic-models-adr-0010)).
`intp_scrape_staleness_seconds` is the age of the sample, and
`intp_build_info` carries the version and the schema.

### JSON Lines

`intp --format jsonl`, the default, writes one object per sample to
standard output, for a script or a log shipper. Every object has the
schema version. `intp --print-schema` describes each metric and names the
backend that serves it and, for the core metrics, why the others were not
chosen. It does not list the metrics of plugins.

### OpenTelemetry

A build with `-Dwith_otel=true` adds `--format otlp`, which posts OTLP
over HTTP, in JSON, to a collector
([ADR-0011](design/0011-otlp-output-sink.md)). It reads the usual
OpenTelemetry variables:

```bash
OTEL_EXPORTER_OTLP_ENDPOINT=http://collector.example:4318 \
    intp --format otlp -i 5s
```

The Debian package is built without it. There, let the collector scrape
the Prometheus endpoint. Services that take their data from a collector,
such as Datadog, New Relic and Dynatrace, need nothing specific in
`intp`.

### IADA

[IADA](https://doi.org/10.1016/j.jss.2022.111491) is the PUCRS
interference-aware scheduler, which reads IntP profiles.
`--format tsv-legacy-v1` writes the seven columns of the original IntP:

```bash
intp --pids "$(pgrep -d, -f my-workload)" -i 1s -d 600s \
     --format tsv-legacy-v1 > profiler.tsv
```

[`convert-profiler-to-meyer.py`](https://github.com/GGRV-PUCRS/across-intp/blob/main/bench/convert-profiler-to-meyer.py)
in across-intp turns such files into the CSV that IADA loads. It expects
the name `profiler.tsv`; `--capture-name` sets another.

### Your own program

- Link with `libintp` and call `intp_subscribe()`, which passes every
  sample to a callback (`intp/intp.h`).
- To add metrics of your own to the output, write a plugin; see
  [PLUGINS.md](PLUGINS.md).

---

## Planned

| Target        | Idea                                                                 |
|---------------|----------------------------------------------------------------------|
| Kubernetes    | A DaemonSet with a Helm chart, a scheduler plugin, a descheduler strategy and a per-node `InterferenceProfile` resource. |
| SLURM         | Prolog and epilog scripts that profile the cgroup of each job, and a SPANK plugin. |
| IADA online   | Samples streamed to the running scheduler.                           |
| Grafana       | Dashboards for one host and for one tenant.                          |
| Streaming     | A Unix socket and gRPC, deferred past 1.0 ([ADR-0005](design/0005-streaming-subscriber-api.md)). |
| Output plugins | `--format <name>` served by a plugin. The interface is in `intp/plugin.h`, but the loader does not load this kind yet. |

Until then, `intp -c` can profile the cgroup of a pod or a job directly.
An adapter goes in `integrations/<target>/`; contributions are welcome.
