#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""serve.py INTP PLUGINS DASHBOARD...: --serve says that it serves once it
answers, does not say it when it cannot, and ends with a signal. Its page says
when the target is gone, and where each metric comes from, and has all metrics of
a plugin. Each dashboard asks for all core metrics, and for nothing that intp
does not export."""

import atexit
import http.client
import json
import os
import re
import signal
import socket
import subprocess
import sys
import tempfile
import time


def bound(port=0):
    """A socket on a port that intp can listen on, and that nobody else gets."""
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    return s


def start(*command, **how):
    """A program that ends with this one at the latest."""
    program = subprocess.Popen(command, **how)
    atexit.register(program.kill)
    return program


def serve(port, *options):
    return start(sys.argv[1], "-i", "20ms",
                 f"--serve=prometheus://127.0.0.1:{port}", *options,
                 stderr=subprocess.PIPE, text=True)


def serving(port, *options, before=""):
    """intp once it serves, which said `before` until then."""
    intp = serve(port, *options)
    said = ""
    while "serving" not in (line := intp.stderr.readline()):
        if not line:
            sys.exit(f"exit {intp.wait()} and never serving")
        said += line
    if before not in said:
        sys.exit(f"no {before!r} before it serves: {said!r}")
    return intp


def page(port, ready):
    """The metrics, once they are `ready`: at first there is no sample yet."""
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=60)
    end = time.monotonic() + 20
    while True:
        conn.request("GET", "/metrics")
        text = conn.getresponse().read().decode()
        if ready(text):
            return text
        if time.monotonic() > end:
            sys.exit(f"never ready: {text}")
        time.sleep(0.01)


def stop(intp):
    intp.send_signal(signal.SIGTERM)
    if intp.wait(timeout=60):
        sys.exit(f"exit {intp.returncode} after SIGTERM")


try:
    ours = bound()
    port = ours.getsockname()[1]
    taken = bound(port)
    taken.listen(1)
    socket.create_connection(taken.getsockname()).close()
except OSError as e:
    print("no loopback interface here:", e)
    sys.exit(77)

intp = serve(port)
said = intp.communicate(timeout=60)[1]
if intp.returncode != 1 or "serving" in said or "in use" not in said:
    sys.exit(f"port taken: exit {intp.returncode}, {said!r}")
taken.close()

# Without a metric there is nothing to serve.
core = "netp nets blk mbw llcmr llcocc cpu".split()
intp = serve(port, *(f"--disable-metric={m}" for m in core))
said = intp.communicate(timeout=60)[1]
if intp.returncode != 1 or "no metric can be measured" not in said:
    sys.exit(f"nothing to serve: exit {intp.returncode}, {said!r}")

# Up to 0.11.0 intp could miss a signal that came right after the message.
end = time.monotonic() + 1
while time.monotonic() < end:
    stop(serving(port))

options = f"--pid={os.getpid()}", "--experimental", "--portable-metrics"
intp = serving(port, *options,
               before=": of the whole host, not only of the target")
served = page(port, lambda text: "intp_scrape_staleness_seconds" in text)
stop(intp)
schema = json.loads(
    subprocess.check_output([sys.argv[1], *options, "--print-schema"]))

# Where each metric comes from is what the schema says.
origin = "backend", "model", "scope", "ceiling_fallback"
said, meant = {}, {}
for line in re.findall(r"^intp_metric_info\{(.*)\} 1$", served, re.M):
    labels = dict(re.findall(r'(\w+)="([^"]*)"', line))
    said[labels["metric"]] = {k: labels[k] for k in origin if k in labels}
for name, m in schema["metrics"].items():
    if m["available"]:
        meant[name.rpartition(".")[2]] = {
            k: json.dumps(m[k]).strip('"') for k in origin if k in m}
if said != meant or said["steal"]["scope"] != "system":
    sys.exit(f"intp_metric_info: {said}, but the schema: {meant}")


def target_up(is_up):
    """Whether a page says so, and has the CPU of the target only then."""
    return lambda text: (
        re.search(r"^intp_target_up\{.*\} (\d)$", text, re.M) or "  ")[1] == \
        str(int(is_up)) and ("\nintp_cpu_ratio{" in text) == is_up


# A process ends for good, and a cgroup can come back.
child = start("sleep", "600")
intp = serving(port, f"--pid={child.pid}")
page(port, target_up(True))
child.kill()
child.wait()
page(port, target_up(False))
stop(intp)
with tempfile.TemporaryDirectory() as top:
    cgroup = os.path.join(top, "x.service")

    def create():
        os.mkdir(cgroup)
        for name, text in ("cgroup.procs", ""), ("cpu.stat", "usage_usec 9\n"):
            with open(os.path.join(cgroup, name), "w", encoding="ascii") as f:
                f.write(text)

    create()
    intp = serving(port, f"--cgroup={cgroup}")
    page(port, target_up(True))
    os.rename(cgroup, cgroup + ".old")
    page(port, target_up(False))
    create()
    page(port, target_up(True))
    stop(intp)
    said = intp.stderr.read()
    if said.count("the cgroup of the target is gone") != 1:
        sys.exit(f"the cgroup was gone once: {said!r}")

# A plugin has metrics of its own only, also when it finds out in init() which,
# and 0/0 is none: Prometheus refuses a page with "-nan".
plugins = sys.argv[2]
if os.stat(plugins).st_uid in (0, os.geteuid()):
    intp = serving(port, f"--plugin-dir={plugins}", "--enable-plugin=many")
    text = page(port, lambda text: "intp_app_many" in text)
    stop(intp)
    given = re.findall(r"^intp_app_many_(\w+)_ratio\{.*\} ([0-9.]+)$", text, re.M)
    meant = {f"m{i:02}": i / 128 for i in range(100)} | {"cpu": 0.5}
    if text.count("\nintp_app") != 101 or given[-1][0] != "cpu" or \
            any(abs(float(v) - meant[k]) > 1e-6 for k, v in given):
        sys.exit(f"not what the plugin gave: {text}")

# In a dashboard, a name that intp does not have looks like a metric that the
# host cannot provide. This host may not provide all of the core metrics, but
# the schema has them, and their units, which are the ends of the names.
ratios = {f"intp_{name.rpartition('.')[2]}_{m['unit']}"
          for name, m in schema["metrics"].items()
          if name.startswith("system.interference.")}
exported = set(re.findall(r"^# TYPE (\S+)", served, re.M))
here = int(re.search(r"^intp_metrics_implemented.* (\d+)$", served, re.M)[1])
if len(ratios & exported) != here:
    sys.exit(f"{here} core metrics, but {ratios & exported} of {ratios}")
exported |= ratios
for path in sys.argv[3:]:
    with open(path, encoding="utf-8") as f:
        asked = set(re.findall(r"intp_\w+", json.dumps(json.load(f))))
    if asked - exported or ratios - asked:
        sys.exit(f"{path}: {asked - exported} not in intp, "
                 f"{ratios - asked} not in the dashboard")
