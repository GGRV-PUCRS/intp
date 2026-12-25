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
intp --serve                                 # 127.0.0.1:9100
intp --serve=prometheus://127.0.0.1:10067    # another port
intp --serve=prometheus://192.0.2.10:10067   # reachable from other hosts
```

The default is also the port of node_exporter: where both run, give `intp`
another one. The endpoint has no authentication and no TLS. To scrape it
from another host, prefer a reverse proxy to a routable address.

[`packaging/systemd/intp-collector.service`](https://github.com/GGRV-PUCRS/intp/blob/main/packaging/systemd/intp-collector.service)
is an example unit that runs it on port 10067, every 5 s and under its own
account. No package installs it: its first lines say how to do that.

```yaml
# scrape config
- job_name: 'intp'
  scrape_interval: 5s
  static_configs:
    - targets: ['127.0.0.1:10067']
```

A scrape gets only the last sample, and `intp` takes one every second by
default. Give it the interval of the scrapes (`-i 5s`), so that the samples
cover all of the time.

`instance` is the address of `intp`, and the host name that `intp` writes
becomes `exported_instance`. Do not set `honor_labels`: two hosts of the same
name, or two `intp` on one host, would then be mixed into one series.

The core metrics are gauges named `intp_<metric>_ratio`. One that the
host cannot provide is left out, never exported as 0, and
`intp_metrics_implemented` counts the ones that are there. A metric of a plugin
has its whole name, such as `intp_app_hello_tick_total`.
`intp_scrape_staleness_seconds` is the age of the sample, and
`intp_build_info` carries the version and the schema.

`intp_metric_info` says in its labels what measures each core and portable
metric (`backend`, `model`), of what (`scope`), and for a share of a speed
whether that speed is a guess (`ceiling_fallback`). Look at it before you compare
two series:

- Some metrics can be those of the whole host (`system`) although the target is
  a service: `nets` always is without eBPF. This leaves such values out:

  ```promql
  intp_nets_ratio{target_kind="cgroup"}
      unless on (instance, exported_instance, cgroup)
      intp_metric_info{metric="nets",scope="system"}
  ```

- Without RDT, `intp_llcocc_ratio` repeats `intp_llcmr_ratio`. Its `backend` is
  then `proxy_from_miss_ratio`
  ([METRICS.md](METRICS.md#semantic-models-adr-0010)).

On a host with containers, virtual machines or a VPN, `intp_netp_ratio` of the
whole host counts a packet at each interface that it passes. With `intp
--force-backend netp:procfs --iface eth0`, where `eth0` is the network card, it
counts once. Without eBPF, that of an `intp` in a container with a network of
its own is only of that network: its `scope` is `netns`.

With a cgroup or processes as the target, `intp_target_up` is 1 while the cgroup
or any of the processes is there, and then 0. The sample in which it becomes 0
can still have the metrics of the target, for the time up to the end. After it
they are left out, and those of the whole host go on.

### Grafana

[`integrations/grafana/`](https://github.com/GGRV-PUCRS/intp/tree/main/integrations/grafana)
has two dashboards for these metrics, one for a host and one for its
services, with the scrape config and the files that set up Grafana. No
package installs them.

### JSON Lines

`intp --format jsonl`, the default, writes one object per sample to
standard output, for a script or a log shipper. Every object has the
schema version, but not where a value comes from. Keep that next to the
samples: `intp --print-schema`, run by the same user with the same options,
names the backend or the plugin behind each metric and has the messages of the
start in `caveats`. For the metrics of `intp` it says of what the values are
(`scope`, which can be the whole host although the target is a service), which
it does not know of those of a plugin, and for the core metrics why the other
backends were not chosen.

A metric that has no value is not in the object; do not take it for 0. A core
metric is never written as a whole number: 0 is `0.0`, for programs that guess
the type of a field from its first value, as Elasticsearch does.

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
| Streaming     | A Unix socket and gRPC, deferred past 1.0 ([ADR-0005](design/0005-streaming-subscriber-api.md)). |
| Output plugins | `--format <name>` served by a plugin. The interface is in `intp/plugin.h`, but the loader does not load this kind yet. |

Until then, `intp -c` can profile the cgroup of a pod or a job directly.
An adapter goes in `integrations/<target>/`; contributions are welcome.
