#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""dashboards.py [--check]: write the two dashboards of dashboards/, or only
say whether they are what this script writes. Change them here, not there."""

import json
import pathlib
import sys

DATA_SOURCE = {"type": "prometheus", "uid": "${datasource}"}
METRICS_MD = "https://github.com/GGRV-PUCRS/intp/blob/main/docs/METRICS.md"
# By name, each theme of Grafana has its own steps of them.
BLUE, ORANGE, PURPLE, GREEN = "blue", "orange", "purple", "green"

# ---- queries ----------------------------------------------------------------


def ratio(metric: str, labels: str) -> str:
    return f"intp_{metric}_ratio{{{labels}}}"


def meant(values: str, metric: str, labels: str) -> str:
    """The values without those that are not what the panel says, as intp tells:
    without RDT llcocc repeats llcmr, and without eBPF some metrics of a service
    are those of the whole host, and in a container they can be only its own."""

    info = f'intp_metric_info{{metric="{metric}"'
    address = "instance, exported_instance"

    def but(what: str) -> str:
        told = f"last_over_time({info},{what}}}[$__rate_interval])"
        return f"({values}) unless on ({address}, target_kind, cgroup) {told}"

    def answers(series: str) -> str:
        return f"sum by ({address}) (count_over_time({series}[$__rate_interval]))"

    if metric == "llcocc":
        values = but('backend!="resctrl"')
        # 0.12.0 does not tell the source, and a step can have samples of it,
        # too: each answer of intp has to tell it.
        told = f"{answers('intp_build_info')} <= {answers(info + '}')}"
        return f"({values}) and on ({address}) ({told})"
    if metric in ("blk", "netp", "nets") and "cgroup" in labels:
        values = but('target_kind="cgroup",scope="system"')
    if metric in ("netp", "nets"):
        values = but('scope="netns"')
    return values


def mean(metric: str, labels: str) -> str:
    """The mean of the samples of each step. Where a step has none, the newest
    one goes on for some scrapes, and not for the 5 minutes of Prometheus."""
    x = ratio(metric, labels)
    newest = f"{x} * 1 and last_over_time({x}[$__rate_interval])"
    return meant(f"avg_over_time({x}[$__interval]) or {newest}", metric, labels)


def mean_of_range(metric: str, labels: str) -> str:
    """One mean for all of the time range."""
    x = ratio(metric, labels)
    all_of_a_step = f"avg_over_time({x}[$__interval])"
    of_a_step = meant(all_of_a_step, metric, labels)
    if of_a_step == all_of_a_step:
        return f"avg_over_time({x}[$__range])"
    return f"avg_over_time(({of_a_step})[$__range:$__interval])"


# ---- parts of a dashboard ---------------------------------------------------


def target(ref: str, expr: str, legend: str, now: bool = False, **more) -> dict:
    return {
        "refId": ref,
        "datasource": DATA_SOURCE,
        "expr": expr,
        "editorMode": "code",
        "instant": now,
        "range": not now,
        "legendFormat": legend,
        **more,
    }


def variable(name: str, label: str, query: str, **more) -> dict:
    return {
        "name": name,
        "label": label,
        "type": "query",
        "datasource": DATA_SOURCE,
        "definition": query,
        "query": {"query": query, "refId": name},
        "refresh": 2,
        "sort": 1,
        "hide": 0,
        "includeAll": False,
        "multi": False,
        **more,
    }


def dashboard(uid: str, title: str, description: str, variables: list, panels: list) -> dict:
    data_source = {
        "name": "datasource",
        "label": "Data source",
        "type": "datasource",
        "query": "prometheus",
        "current": {"selected": False, "text": "default", "value": "default"},
        "refresh": 1,
        "hide": 0,
        "includeAll": False,
        "multi": False,
    }
    to_the_other = {
        "title": "Dashboards of intp",
        "type": "dashboards",
        "tags": ["intp"],
        "asDropdown": True,
        "includeVars": True,
        "keepTime": True,
        "targetBlank": False,
        "icon": "external link",
        "tooltip": "",
        "url": "",
    }
    to_the_text = {
        "title": "What each metric measures",
        "type": "link",
        "icon": "doc",
        "targetBlank": True,
        "url": METRICS_MD,
    }
    for i, p in enumerate(panels, 1):
        p["id"] = i
    return {
        "uid": uid,
        "title": title,
        "description": description,
        "tags": ["intp"],
        "schemaVersion": 39,
        "version": 1,
        "editable": True,
        "graphTooltip": 1,
        "refresh": "5s",
        "time": {"from": "now-15m", "to": "now"},
        "timezone": "browser",
        "annotations": {"list": []},
        "links": [to_the_other, to_the_text],
        "templating": {"list": [data_source, *variables]},
        "panels": panels,
    }


def panel(
    kind: str,
    title: str,
    description: str,
    place: tuple,
    targets: list,
    field: dict,
    options: dict,
    overrides: tuple = (),
    **more,
) -> dict:
    """place: x, y, width and height, on a grid of 24 columns."""
    return {
        "id": 0,
        "type": kind,
        "title": title,
        "description": description,
        "datasource": DATA_SOURCE,
        "gridPos": dict(zip("xywh", place)),
        **more,
        "targets": targets,
        "fieldConfig": {"defaults": field, "overrides": list(overrides)},
        "options": options,
    }


def override(name: str, **properties) -> dict:
    """What is different for one series or column. A _ in a name is a dot."""
    return {
        "matcher": {"id": "byName", "options": name},
        "properties": [{"id": k.replace("_", "."), "value": v} for k, v in properties.items()],
    }


def fixed(colour: str) -> dict:
    return {"mode": "fixed", "fixedColor": colour}


def stat(title: str, description: str, x: int, expr: str, field: dict, text: str = "value") -> dict:
    return panel(
        "stat",
        title,
        description,
        (x, 0, 6, 3),
        [target("A", expr, "{{version}}" if text == "name" else "__auto", now=True)],
        {"color": fixed("text"), **field},
        {
            "reduceOptions": {"calcs": ["lastNotNull"], "fields": "", "values": False},
            "colorMode": "value",
            "graphMode": "none",
            "justifyMode": "auto",
            "textMode": text,
        },
    )


LINE = {
    "drawStyle": "line",
    "lineInterpolation": "linear",
    "lineWidth": 2,
    "fillOpacity": 10,
    "showPoints": "auto",
    "spanNulls": False,
}

# ---- one host ---------------------------------------------------------------

THIS_INTP = 'exported_instance="$host",instance="$instance"'
HOST = f'{THIS_INTP},target_kind="system"'
HOSTS = 'label_values(intp_cpu_ratio{target_kind=~"system|cgroup"}, exported_instance)'
# Looking back over the range also finds them where it ends after now.
UP = 'last_over_time(up{instance="$instance"}[$__range])'
VERSION = f"topk(1, max_over_time(timestamp(intp_build_info{{{THIS_INTP}}})[$__range:$__interval]))"


def last_of(metric: str) -> str:
    """The last value, or none when Prometheus does not reach intp any more."""
    return f"last_over_time({metric}{{{THIS_INTP}}}[$__range]) and on (instance) {UP} == 1"


def host_lines(title: str, description: str, place: tuple, series: list) -> dict:
    """series: the metric, the name and the colour of each line."""
    return panel(
        "timeseries",
        title,
        description,
        place,
        [target(ref, mean(m, HOST), name) for ref, (m, name, _) in zip("ABC", series)],
        {
            "unit": "percentunit",
            "min": 0,
            "max": 1,
            "noValue": "No value in this time: Prometheus does not reach intp, intp runs with a "
            "target, or it cannot measure this here",
            "color": {"mode": "palette-classic"},
            "custom": LINE,
        },
        {
            "legend": {
                "displayMode": "table",
                "placement": "bottom",
                "showLegend": True,
                "calcs": ["lastNotNull", "mean"],
            },
            "tooltip": {"mode": "multi", "sort": "none"},
        },
        [override(name, color=fixed(colour)) for _, name, colour in series],
    )


def busy_strip(place: tuple) -> dict:
    rows = [
        ("cpu", "CPU"),
        ("mbw", "Memory bandwidth (mbw)"),
        ("blk", "Disk (blk)"),
        ("netp", "Network link (netp)"),
        ("nets", "Network stack (nets)"),
    ]
    steps = [
        ("dark-blue", None),
        ("light-blue", 0.2),
        ("yellow", 0.4),
        ("orange", 0.6),
        ("dark-red", 0.8),
    ]
    return panel(
        "status-history",
        "Where the host is busy: $host",
        "One row for each resource that intp measures here. A cell is the mean of its time, which "
        "grows with the time range: a short peak does not show in a long one. Where there is no "
        "cell there is no value. 100 % is all CPUs busy, the peak memory bandwidth of all sockets, "
        "or the speed of the network link in one direction, although both directions count. For "
        "the disks it is one request at every moment, and for the network stack the time of one "
        "CPU. The link, the disks and the network stack can do more than that, but their values "
        "stop there, at 99 % without eBPF. The cache has a panel of its own, since a full cache is "
        "normal.",
        place,
        [target(ref, mean(m, HOST), name) for ref, (m, name) in zip("ABCDE", rows)],
        {
            "unit": "percentunit",
            "min": 0,
            "max": 1,
            "decimals": 0,
            "color": {"mode": "thresholds"},
            "thresholds": {
                "mode": "absolute",
                "steps": [{"color": c, "value": v} for c, v in steps],
            },
            "custom": {"fillOpacity": 100, "lineWidth": 0},
        },
        {
            "showValue": "never",
            "rowHeight": 0.9,
            "colWidth": 0.8,
            "legend": {"showLegend": True, "displayMode": "list", "placement": "bottom"},
            "tooltip": {"mode": "single", "sort": "none"},
        },
        maxDataPoints=90,
    )


def origins(place: tuple) -> dict:
    columns = {
        "metric": "Metric",
        "backend": "Measured by",
        "model": "Which gives",
        "ceiling_fallback": "Its 100 %",
    }
    guess = {"true": {"text": "a guess", "color": "orange"}, "false": {"text": "known"}}
    return panel(
        "table",
        "What measures each metric",
        "The source that intp chose on this host for each metric, and what it gives, by the names "
        "of intp --print-schema. Where 100 % is a guess, the values show how a load changes, but "
        "not how close it is to the limit: intp says when it starts what it guessed, and which "
        "option sets it. Metrics that nothing measures here are not in the list.",
        place,
        [target("A", f"intp_metric_info{{{HOST}}}", "", now=True, format="table")],
        {
            "noValue": "No value: Prometheus does not reach intp, or intp is older than this panel",
            "custom": {"align": "auto", "filterable": False, "inspect": False},
        },
        {
            "showHeader": True,
            "cellHeight": "sm",
            "sortBy": [{"displayName": "Metric", "desc": False}],
        },
        [
            override(
                "Its 100 %",
                noValue="",
                mappings=[{"type": "value", "options": guess}],
                custom_cellOptions={"type": "color-text"},
            ),
            # The portable metrics have none.
            override("Which gives", noValue=""),
        ],
        transformations=[
            {
                "id": "filterFieldsByName",
                "options": {"include": {"names": list(columns)}},
            },
            {
                "id": "organize",
                "options": {
                    "indexByName": {c: i for i, c in enumerate(columns)},
                    "renameByName": columns,
                },
            },
        ],
    )


def host_dashboard() -> dict:
    yes_no = {
        "0": {"text": "no", "color": "red", "index": 1},
        "1": {"text": "yes", "index": 0},
    }
    age = [
        {"color": "text", "value": None},
        {"color": "orange", "value": 10},
        {"color": "red", "value": 60},
    ]
    return dashboard(
        "intp-host",
        "intp: one host",
        "The seven core metrics of intp for one host, from Prometheus.",
        [
            variable("host", "Host", HOSTS),
            variable(
                "instance",
                "Address of intp",
                'label_values(intp_cpu_ratio{target_kind="system",exported_instance="$host"}, '
                "instance)",
            ),
        ],
        [
            stat(
                "intp answers",
                "Whether Prometheus reached intp at its last try in this time.",
                0,
                UP,
                {"noValue": "not scraped", "mappings": [{"type": "value", "options": yes_no}]},
            ),
            stat("intp version", "The last one in this time.", 6, VERSION, {}, text="name"),
            stat(
                "Metrics in the last sample",
                "How many of the seven core metrics had a value in the last sample. One without a "
                "value is left out and never shown as 0: the host cannot provide it, intp may not "
                "read it, or it had none in this sample. llcocc counts also where it only repeats "
                "llcmr. intp --print-schema, run by the same user with the same options, says "
                "which ones it can measure here, and why not the others.",
                12,
                last_of("intp_metrics_implemented"),
                {"unit": "suffix: of 7", "decimals": 0},
            ),
            stat(
                "Age of the sample",
                "Time between the measurement and the scrape. It stays below the interval of intp. "
                "When it goes on growing, intp no longer measures, and the other panels repeat its "
                "last values. The colours fit an interval of up to 10 s.",
                18,
                last_of("intp_scrape_staleness_seconds"),
                {
                    "unit": "s",
                    "decimals": 0,
                    "color": {"mode": "thresholds"},
                    "thresholds": {"mode": "absolute", "steps": age},
                },
            ),
            busy_strip((0, 3, 24, 8)),
            host_lines(
                "CPU",
                "Busy share of the time of all CPUs.",
                (0, 11, 12, 9),
                [("cpu", "CPU", BLUE)],
            ),
            host_lines(
                "Cache and memory",
                "llcmr is the share of the cache requests that miss, llcocc how full the "
                "last-level cache is, mbw the share of the peak memory bandwidth. A full cache is "
                "normal, and the misses can be high on an idle host. llcocc can fall while a "
                "program reads from a disk, and that is not free cache: the data from the disk can "
                "push the rest out without being counted. A load on one socket of two stops at "
                "50 % in llcocc and mbw. 100 % of mbw is a guess where intp could not read the "
                "speed of the memory, as without root: the last panel says so. llcocc needs RDT or "
                "the vendor's equivalent: without it intp repeats llcmr there, and this panel "
                "leaves it out.",
                (12, 11, 12, 9),
                [
                    ("llcmr", "Cache miss ratio (llcmr)", ORANGE),
                    ("llcocc", "Cache occupancy (llcocc)", PURPLE),
                    ("mbw", "Memory bandwidth (mbw)", GREEN),
                ],
            ),
            host_lines(
                "Disk",
                "Share of the time in which the disks have requests. With eBPF, requests that run "
                "at the same time add up, and those of several disks always do. The value stops at "
                "100 % (99 % without eBPF), which is not the limit of an SSD or of several disks. "
                "Without eBPF the kernel does not measure this time on every version: intp says so "
                "when it starts.",
                (0, 20, 12, 8),
                [("blk", "Disk (blk)", BLUE)],
            ),
            host_lines(
                "Network",
                "netp: bytes sent and received on all interfaces but lo, as a share of the speed "
                "of the link, or of 1 Gbit/s, a guess, where the kernel does not know that speed, "
                "as in many virtual machines and on Wi-Fi. On a host with containers the same "
                "bytes count at every interface that they pass. An intp without eBPF in a "
                "container can have only the netp of that container, which this panel leaves out. "
                "nets: time of the kernel on packets; 100 % is the time of one CPU.",
                (12, 20, 12, 8),
                [
                    ("netp", "Network link (netp)", BLUE),
                    ("nets", "Network stack (nets)", ORANGE),
                ],
            ),
            origins((0, 28, 24, 10)),  # a row for each of the seven metrics
        ],
    )


# ---- the services of one host -----------------------------------------------

SERVICES = 'exported_instance="$host",target_kind="cgroup",cgroup=~"$service"'
WHOLE_HOST = 'exported_instance="$host",target_kind="system"'
# The last part of the path, which may end in a slash.
NAME = '"service", "$1", "cgroup", ".*/([^/]+)/*"'


def of_services(metric: str) -> str:
    """The means, and nothing (NaN) for a service without a value where another
    one has one: the panels then list the same services in the same order, and
    Grafana gives a service the same colour in each."""
    m = mean(metric, SERVICES)
    if metric != "cpu":
        some = f"last_over_time({ratio(metric, SERVICES)}[$__rate_interval])"
        some = meant(some, metric, SERVICES)
        m += f" or ({ratio('cpu', SERVICES)} * NaN and on() ({some}))"
    return f"label_replace({m}, {NAME})"


def service_lines(metric: str, title: str, needs: str, description: str, place: tuple) -> dict:
    dashes = {"fill": "dash", "dash": [6, 6]}
    return panel(
        "timeseries",
        title,
        description,
        place,
        [
            target("A", of_services(metric), "{{service}}"),
            target("B", mean(metric, WHOLE_HOST), "whole host"),
        ],
        {
            "unit": "percentunit",
            "min": 0,
            "noValue": f"No value in this time: {needs}",
            "color": {"mode": "palette-classic"},
            "custom": {**LINE, "axisSoftMax": 0.1},
        },
        {
            "legend": {
                "displayMode": "list",
                "placement": "bottom",
                "showLegend": True,
                "calcs": [],
            },
            "tooltip": {"mode": "multi", "sort": "desc"},
        },
        [
            override(
                "whole host",
                color=fixed("#8E8E8E"),
                custom_fillOpacity=0,
                custom_lineStyle=dashes,
            )
        ],
    )


def service_table(place: tuple) -> dict:
    columns = [
        ("cpu", "CPU"),
        ("mbw", "Memory bandwidth"),
        ("llcocc", "Cache occupancy"),
        ("llcmr", "Cache miss ratio"),
        ("blk", "Disk"),
        ("netp", "Network link"),
        ("nets", "Network stack"),
    ]
    refs = "ABCDEFG"
    labels = 'exported_instance="$host",target_kind=~"system|cgroup",cgroup=~"$service|"'

    def rows(metric: str) -> str:
        m = f'label_replace({mean_of_range(metric, labels)}, "service", "whole host", "cgroup", "")'
        return f"avg by (service, instance) (label_replace({m}, {NAME}))"

    plain = {"type": "auto"}
    return panel(
        "table",
        "Mean of the time measured: $host",
        "One row for each service and one for the whole host. A value is the mean of the time in "
        "which intp measured it, not of all the time shown: a service that ran for 2 minutes of an "
        "hour has the mean of those 2 minutes, and can be above the whole host. The cache miss "
        "ratio is 0 % while a service makes no cache requests, which lowers its mean. Where it "
        'says "no value", see the panel of the metric.',
        place,
        [target(r, rows(m), "", now=True, format="table") for r, (m, _) in zip(refs, columns)],
        {
            "unit": "percentunit",
            "min": 0,
            "max": 1,
            "decimals": 1,
            "noValue": "no value",
            "color": fixed(BLUE),
            "custom": {
                "align": "auto",
                "cellOptions": {"type": "gauge", "mode": "basic", "valueDisplayMode": "text"},
                "minWidth": 100,
                "filterable": False,
                "inspect": False,
            },
        },
        {
            "showHeader": True,
            "cellHeight": "sm",
            "sortBy": [{"displayName": "CPU", "desc": True}],
            "footer": {"show": False, "reducer": ["sum"], "countRows": False, "fields": ""},
        },
        [
            override("Service", custom_cellOptions=plain, custom_width=190),
            override("Address of intp", custom_cellOptions=plain, custom_width=150),
        ],
        transformations=[
            {"id": "merge", "options": {}},
            {
                "id": "organize",
                "options": {
                    "excludeByName": {"Time": True},
                    # The address has no place here, and so comes last.
                    "indexByName": {
                        "service": 0,
                        **{f"Value #{r}": i for i, r in enumerate(refs, 1)},
                    },
                    "renameByName": {
                        "service": "Service",
                        "instance": "Address of intp",
                        **{f"Value #{r}": name for r, (_, name) in zip(refs, columns)},
                    },
                },
            },
        ],
    )


def services_dashboard() -> dict:
    rdt = "it needs RDT or the vendor's equivalent, and intp as root"
    ebpf = "for a service it needs eBPF"
    counters = "it needs the counters of the processor, and root or CAP_PERFMON to use them"
    return dashboard(
        "intp-services",
        "intp: services of one host",
        "The seven core metrics of intp for each service that an intp of its own measures, next to "
        "those of the whole host, from Prometheus.",
        [
            variable("host", "Host", HOSTS),
            variable(
                "service",
                "Service",
                'label_values(intp_cpu_ratio{target_kind="cgroup",exported_instance="$host"}, '
                "cgroup)",
                regex=r"/(?<value>.*\/(?<text>[^\/]+)\/*)/",
                includeAll=True,
                allValue=".+",
                multi=True,
                current={"selected": True, "text": ["All"], "value": ["$__all"]},
            ),
        ],
        [
            service_table((0, 0, 24, 7)),
            service_lines(
                "cpu",
                "CPU",
                "no intp measures a service of this host",
                "Share of the time of all CPUs. A service that fills one CPU of 64 reads 1.6 %.",
                (0, 7, 12, 8),
            ),
            service_lines(
                "mbw",
                "Memory bandwidth (mbw)",
                rdt,
                "Share of the peak memory bandwidth of all sockets. That of a service needs RDT or "
                "the vendor's equivalent, and intp as root.",
                (12, 7, 12, 8),
            ),
            service_lines(
                "llcocc",
                "Cache occupancy (llcocc)",
                rdt,
                "Share of the last-level cache of all sockets that holds data of the service. What "
                "the service had there before intp started is missing until it is replaced. It "
                "needs RDT or the vendor's equivalent, and intp as root. Without them intp repeats "
                "llcmr there, and this panel leaves it out. While a program reads from a disk, the "
                "values of several services can fall together, and that is not free cache: the data "
                "from the disk can push theirs out without being counted for anyone.",
                (0, 15, 12, 8),
            ),
            service_lines(
                "llcmr",
                "Cache miss ratio (llcmr)",
                counters,
                "Share of the cache requests of the service that miss. 0 % also means that it made "
                "none: these samples count in every mean, which is then too low for a service that "
                "rests part of the time. It needs the counters of the processor, and root or "
                "CAP_PERFMON to use them. The value of the whole host is not the sum of the "
                "services.",
                (12, 15, 12, 8),
            ),
            service_lines(
                "blk",
                "Disk (blk)",
                f"{ebpf} or the io controller",
                "Time of the disks on the requests of the service. Those that run at the same time "
                "add up, and the value stops at 100 %, which is not the limit of an SSD. Without "
                "the io controller, which IOAccounting=yes in the unit of the service turns on, "
                "what the kernel writes to the disk later is missing. Without eBPF it is the bytes "
                "of the service as a share, up to 99 %, of a fixed speed for that kind of disk, "
                "which does not compare with the whole host. Without both, intp has only the value "
                "of the whole host, which this panel does not show as that of the service.",
                (0, 23, 8, 8),
            ),
            service_lines(
                "netp",
                "Network link (netp)",
                f"{ebpf} or a network namespace without intp",
                "Bytes of the sockets that were made in the service, without those on lo, as a "
                "share of the speed of the link. Without eBPF it is the traffic of the network "
                "namespace of the service. Where intp is in the same one, as in that of the host, "
                "it has only the value of all there, which this panel does not show as that of "
                "the service.",
                (8, 23, 8, 8),
            ),
            service_lines(
                "nets",
                "Network stack (nets)",
                ebpf,
                "Time of the kernel on packets; 100 % is the time of one CPU. That of a service is "
                "a guess by its share of the bytes. Without eBPF intp has only the value of the "
                "whole host, which this panel does not show as that of the service.",
                (16, 23, 8, 8),
            ),
        ],
    )


def main() -> None:
    if sys.argv[1:] not in ([], ["--check"]):
        sys.exit(__doc__)
    for d in host_dashboard(), services_dashboard():
        path = pathlib.Path(__file__).parent / "dashboards" / f"{d['uid']}.json"
        text = json.dumps(d, indent=2, ensure_ascii=False) + "\n"
        if not sys.argv[1:]:
            path.write_text(text, encoding="utf-8")
        elif path.read_text(encoding="utf-8") != text:
            sys.exit(f"{path} is not what {__file__} writes: run it")


if __name__ == "__main__":
    main()
