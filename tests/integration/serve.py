#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""serve.py INTP: --serve says that it serves once it answers, does not say it
when it cannot, and ends with a signal."""

import http.client
import os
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
    conn.request("GET", "/metrics")
    if b"intp_build_info" not in conn.getresponse().read():
        sys.exit("serving, but without the metrics")
finally:
    intp.send_signal(signal.SIGTERM)
sys.exit(intp.wait(timeout=60))
