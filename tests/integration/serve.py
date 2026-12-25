#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""serve.py INTP DASHBOARD...: --serve says that it serves once it answers, does
not say it when it cannot, and ends with a signal. Each dashboard asks for all
core metrics, and for nothing that intp does not export."""

import http.client
import json
import os
import re
import signal
import socket
import subprocess
import sys
import time


def bound(port=0):
    """A socket on a port that intp can listen on, and that nobody else gets."""
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    return s


def serve(port, *options):
    return subprocess.Popen(
        [sys.argv[1], "-i", "20ms", f"--serve=prometheus://127.0.0.1:{port}",
         *options], stderr=subprocess.PIPE, text=True)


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
    intp = serving(port)
    intp.send_signal(signal.SIGTERM)
    if intp.wait(timeout=60):
        sys.exit(f"exit {intp.returncode} after SIGTERM")

intp = serving(port, f"--pid={os.getpid()}",
               before=": of the whole host, not only of the target")
try:
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=60)
    page = ""
    end = time.monotonic() + 60
    while "intp_scrape_staleness_seconds" not in page:  # no sample yet
        if time.monotonic() > end:
            sys.exit(f"serving, but without the metrics: {page!r}")
        conn.request("GET", "/metrics")
        page = conn.getresponse().read().decode()
finally:
    intp.send_signal(signal.SIGTERM)
if intp.wait(timeout=60):
    sys.exit(f"exit {intp.returncode} after SIGTERM")

# In a dashboard, a name that intp does not have looks like a metric that the
# host cannot provide. This host may not provide all of the core metrics, but
# the schema has them, and their units, which are the ends of the names.
schema = json.loads(subprocess.check_output([sys.argv[1], "--print-schema"]))
ratios = {f"intp_{name.rpartition('.')[2]}_{m['unit']}"
          for name, m in schema["metrics"].items()
          if name.startswith("system.interference.")}
exported = set(re.findall(r"^# TYPE (\S+)", page, re.M))
here = int(re.search(r"^intp_metrics_implemented.* (\d+)$", page, re.M)[1])
if len(ratios & exported) != here:
    sys.exit(f"{here} core metrics, but {ratios & exported} of {ratios}")
exported |= ratios
for path in sys.argv[2:]:
    with open(path, encoding="utf-8") as f:
        asked = set(re.findall(r"intp_\w+", json.dumps(json.load(f))))
    if asked - exported or ratios - asked:
        sys.exit(f"{path}: {asked - exported} not in intp, "
                 f"{ratios - asked} not in the dashboard")
