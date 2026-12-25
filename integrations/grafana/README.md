# Grafana

Two dashboards for what `intp` measures. `intp --serve` works as an
exporter, Prometheus stores what it reads from it, and Grafana draws it:

```text
intp --serve  ->  Prometheus  ->  Grafana
```

- **intp: one host** shows how busy the CPUs, the memory, the disks and the
  network of a host are.
- **intp: services of one host** shows how much of them each service uses,
  next to the whole host. Every service needs an `intp` of its own.

They show the seven core metrics: `cpu`, `mbw` (memory bandwidth), `llcocc`
(how full the last-level cache is), `llcmr` (the cache requests that miss),
`blk` (disks), `netp` (network link) and `nets` (time of the kernel on
packets). `llcocc`, and `mbw` of a service, need Intel RDT or the equivalent of
another vendor, by which the processor counts what a group of threads uses.
[METRICS.md](../../docs/METRICS.md) explains them all.

| File                            | What it is                                                  |
|---------------------------------|-------------------------------------------------------------|
| `dashboards/intp-host.json`     | The dashboard of a host.                                    |
| `dashboards/intp-services.json` | The dashboard of its services.                              |
| `dashboards.py`                 | Writes the two dashboards. Change it, not the JSON files.   |
| `prometheus.yml`                | The scrape config.                                          |
| `provisioning/`                 | Data source and dashboards for a Grafana set up from files. |

## Set it up

You need a clone of this repository, `intp`
([installing](../../README.md#installing)),
[Prometheus](https://prometheus.io/docs/prometheus/latest/installation/)
(on Debian and Ubuntu, `sudo apt install prometheus`) and
[Grafana](https://grafana.com/docs/grafana/latest/setup-grafana/installation/).
Run the commands in this directory.

1. Start `intp`. Its default port, 9100, is also the one of node_exporter, so
   give it another:

   ```bash
   sudo intp -i 5s --serve=prometheus://127.0.0.1:10067
   ```

   `-i` is the `scrape_interval` of `prometheus.yml`. Keep the two equal: a
   scrape gets only the last sample.

   After 5 seconds, this shows the metrics in another terminal. One that the
   host cannot provide is left out:

   ```bash
   curl -s http://127.0.0.1:10067/metrics | grep '^intp_.*_ratio'
   ```

2. Add the job of `prometheus.yml` to the `scrape_configs` of Prometheus. If it
   already has a job named `intp`, change that one instead: Prometheus does not
   start with two of the same name. In the config that Debian and Ubuntu
   install, `scrape_configs` is the last section, so this adds the job to it:

   ```bash
   sed -n '/- job_name: intp/,$p' prometheus.yml | sudo tee -a /etc/prometheus/prometheus.yml
   promtool check config /etc/prometheus/prometheus.yml
   sudo systemctl reload prometheus
   ```

   After some seconds, this prints a line with `=> 1`:

   ```bash
   promtool query instant http://localhost:9090 'up{job="intp"}'
   ```

3. In Grafana, add Prometheus under *Connections*, *Data sources*, with the
   URL `http://localhost:9090`. Then import the two files of `dashboards/`
   under *Dashboards*, *New*, *Import*.

   To set it up from files instead:

   ```bash
   sudo install -D -m 644 -t /var/lib/grafana/intp dashboards/*.json
   sudo install -m 644 provisioning/dashboards/intp.yml /etc/grafana/provisioning/dashboards/
   sudo install -m 644 provisioning/datasources/intp.yml /etc/grafana/provisioning/datasources/
   sudo systemctl restart grafana-server
   ```

   Leave the data source out where Grafana already has one for this
   Prometheus. The dashboards are in the folder *intp*.

At the top of a dashboard, choose the data source and the host.

### Keep it running

[`intp-collector.service`](../../packaging/systemd/intp-collector.service) is
an example unit with the port and the interval of step 1. It starts
`/usr/bin/intp`, which is the one of the packages: one that you built is in
`/usr/local/bin`. Stop the `intp` of step 1, and install the unit:

```bash
sudo install -m 644 ../../packaging/systemd/intp-sysusers.conf /usr/lib/sysusers.d/intp.conf
sudo systemd-sysusers
sudo install -m 644 ../../packaging/systemd/intp-collector.service /etc/systemd/system/
sudo install -m 644 ../../packaging/systemd/sys-fs-resctrl.mount /etc/systemd/system/
sudo systemctl daemon-reload
```

Leave `sys-fs-resctrl.mount` out where `/etc/fstab` mounts resctrl: it would
take the place of that line.

The account that it uses cannot read the speed of the memory or use the eBPF
programs for the network: `mbw` is then a share of a guess, about twice too high
with DDR5 memory. To have both, let it run as root. `sudo systemctl edit
intp-collector` takes these lines:

```ini
[Service]
User=root
Group=root
```

Start it, now and at each boot:

```bash
sudo systemctl enable intp-collector
sudo systemctl restart intp-collector
```

### Services

Start one more `intp` for each service, on a port of its own and as root. This
unit, `/etc/systemd/system/intp-web.service`, starts and measures with
`web.service`:

```ini
[Unit]
Description=intp for web.service
Wants=sys-fs-resctrl.mount
After=web.service sys-fs-resctrl.mount

[Service]
ExecStart=/usr/bin/intp -i 5s --cgroup /sys/fs/cgroup/system.slice/web.service --serve=prometheus://127.0.0.1:10068
CapabilityBoundingSet=CAP_BPF CAP_PERFMON CAP_SYS_ADMIN CAP_DAC_OVERRIDE
Restart=on-failure
RestartSec=2

[Install]
WantedBy=web.service
```

```bash
sudo systemctl set-property web.service IOAccounting=yes
sudo systemctl enable intp-web
sudo systemctl restart intp-web
```

The first command gives the service the io controller, which has to be there
before `intp` starts. Without it, `blk` is without what the kernel writes to
the disk later.

Add `127.0.0.1:10068` to the `targets` of the job, and reload Prometheus.

- `systemctl show -P ControlGroup web.service` prints the path below
  `/sys/fs/cgroup` while the service runs. A slice works as well. So does a
  container, until it is made anew: its path has its ID. Start it with
  `--cgroup-parent=web.slice` and measure that slice.
- Measure a service only once: of two `intp`, one has no `mbw` and no
  `llcocc`.
- `llcocc` is without what the service had in the cache before `intp` started,
  until that is replaced
  ([METRICS.md](../../docs/METRICS.md#sampling-cadence-and-pid-attribution)).
- The package for Ubuntu 22.04 has no eBPF. A service then has no `nets`, and
  can be without `netp`, and without `blk` when it has no io controller: `intp`
  measures them only for the whole host, and the dashboard leaves them out.
- Each `intp` slows down the loads that use the network a lot, also those that
  it does not measure: one took 5 % from processes that exchange data over the
  loopback interface, five took 19 % and twenty took half. With
  `--engine=stable` they lost nothing, but a service is then without `nets`
  and mostly without `netp`, and its `blk` is a guess.
- `llcmr` of a service that uses the network a lot reads some points too low
  ([METRICS.md](../../docs/METRICS.md#effect-on-the-load)).
- With `intp` 0.12.0, `llcmr` and `mbw` of the whole host can be missing
  while another `intp` measures a service. On Linux 6.2 to 6.6.1 and Red Hat
  Enterprise Linux 9.3 and 9.4, `mbw` still can with later versions.

### More hosts

On each host, give `intp` the address at which Prometheus reaches it. It has to
be an IPv4 number: with a name or an IPv6 number, `intp` stays on 127.0.0.1.
For the example unit, `sudo systemctl edit intp-collector` takes these lines,
where 192.0.2.10 is the host and 192.0.2.1 is Prometheus. Restart it then:

```ini
[Service]
ExecStart=
ExecStart=/usr/bin/intp -i 5s --serve=prometheus://192.0.2.10:10067
IPAddressAllow=192.0.2.1
```

Add `192.0.2.10:10067` to the `targets` too. The endpoint has no password and no
encryption: let only Prometheus reach the port, or put a reverse proxy in
front.

## What they show

- Every value is a share, from 0 to 100 %. The text of each panel, under its
  *i*, says of what.
- A point or a cell is the mean of its time, which grows with the time range: a
  short peak does not show in a whole day. The table of the services has the
  mean of the time in which a service was measured, not of all the time shown.
- The list of hosts has those with a value in the time shown: for one that
  stopped, choose a longer time.
- On a host with containers behind a bridge, `netp` of the whole host counts
  their traffic three or four times. With `--force-backend netp:procfs --iface
  eth0`, where `eth0` is the network card, `intp` counts it once.
- *What measures each metric*, in the dashboard of a host, has the source of
  each value and whether its 100 % is a guess. When it starts, `intp` says more,
  such as `netp: 100 % is a guess, 1 Gbit/s`: read it in the terminal, or with
  `journalctl -u intp-collector`.
- An `intp` that hangs still answers, and its lines then stay flat. *Age of the
  sample* in the dashboard of a host shows this; the dashboard of the services
  does not.
- What has the name of something else is left out: `llcocc` where `intp`
  repeats `llcmr`, as it does without RDT or the vendor's equivalent, the
  metrics of a service that are those of the whole host, and those of the host
  that an `intp` in a container has only of the network of that container. The
  dashboards know this from `intp_metric_info`, which 0.12.0 does not have: with
  it `llcocc` is always left out, and the others are not. When `intp` starts
  again with another source, the step with values of both is left out, too.
- The dashboard of a host shows the `intp` that measures all of it. One with a
  target is only in the dashboard of the services, if the target is a cgroup.
- The portable metrics (`--experimental --portable-metrics`) are exported,
  but not drawn.

## Tested with

Prometheus 2.45.3 and 3.5.0, Grafana 11.6.0 and 13.2.4, with the values of two
hosts: a 2x Xeon Silver 4514Y server with RDT, and a laptop without RDT where
`intp` ran without root, so that `mbw`, `llcocc` and `llcmr` have no value. A
host without RDT where `intp` runs as root was only imitated: on the server, by
an `intp` that was told not to use RDT and the memory controllers
(`--disable-backend`), and with invented values for the services.
