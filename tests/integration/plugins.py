#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""plugins.py INTP DIR: from the plugins of the tests, in DIR, intp takes what
they declare, under names that nothing else has."""

import json
import os
import subprocess
import sys

intp, plugins = sys.argv[1:]
if os.stat(plugins).st_uid not in (0, os.geteuid()):
    print("the plugins are of another user, whom intp does not trust")
    sys.exit(77)


def command(enabled, *options):
    return [intp, f"--plugin-dir={plugins}", f"--enable-plugin={enabled}",
            "-i", "20ms", *options]


def run(*args):
    done = subprocess.run(command(*args), capture_output=True, text=True,
                          check=True)
    return done.stdout, done.stderr


# All that it declares, except for 0/0 and what it gives in another unit, and
# nothing else.
numbered = {f"app.many.m{i:02}": i / 128 for i in range(100)}
out, said = run("many", "-d", "100ms", "-f", "jsonl")
for line in out.splitlines():
    metrics = json.loads(line)["metrics"]
    if metrics.pop("system.interference.cpu", 0) == 123:
        sys.exit("a plugin replaced a core metric")
    given = {k: v for k, v in metrics.items() if k.startswith("app.")}
    if given.pop("app.many.cpu") != 0.5 or given.keys() != numbered.keys() or \
            any(abs(given[k] - v) > 1e-6 for k, v in numbered.items()):
        sys.exit(f"not what the plugin gave: {given}")
for what in ("gives metrics that it does not declare;",
             "gives app.many.time in ms and declares it in s;"):
    if said.count(f"plugin 'many' {what}") != 1:
        sys.exit(f"not told once, {what!r}: {said!r}")

# A name that intp has, one that could be, some that Prometheus takes for that
# of another metric, and one that does not fit there.
out, said = run("many,nameless,own,punctuation,pressure,staleness,long",
                "--print-schema")
given = {m for m in json.loads(out)["metrics"] if "interference" not in m}
if given != numbered.keys() | {f"app.many.{m}" for m in ("cpu", "none", "time")}:
    sys.exit(f"not the metrics of one plugin: {given}")
for why in ("metric 'cpu' has no namespace",
            "metric 'system.portable.steal' is in a namespace of intp",
            "metric 'app.many-cpu' is there already",
            "metric 'psi.mem' has the name of one of intp in Prometheus",
            "metric 'scrape.staleness' has the name of one of --serve",
            "xxx' has a name that is too long"):
    if why not in said:
        sys.exit(f"no {why!r}: {said!r}")

# One that always fails is not asked for ever, and intp says so.
with subprocess.Popen(command("stops"), stdout=subprocess.DEVNULL,
                      stderr=subprocess.PIPE, text=True) as p:
    for line in p.stderr:
        if "'stops' failed in 8 samples in a row" in line:
            break
    else:
        sys.exit("a plugin that fails was not told")
    p.terminate()
