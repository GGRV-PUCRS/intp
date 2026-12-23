#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""serve.py INTP: --serve says that it serves once it answers, and does not
say it when it cannot."""

import errno
import http.client
import os
import signal
import socket
import subprocess
import sys


def serve(port):
    return subprocess.Popen(
        [sys.argv[1], "-i", "100ms", f"--serve=prometheus://127.0.0.1:{port}"],
        stderr=subprocess.PIPE, text=True)


taken = socket.socket()
try:
    taken.bind(("127.0.0.1", 0))
    taken.listen(1)
    socket.create_connection(taken.getsockname()).close()
except OSError as e:
    print("no loopback interface here:", e)
    sys.exit(77)
port = taken.getsockname()[1]

in_use = os.strerror(errno.EADDRINUSE)
intp = serve(port)
said = intp.communicate(timeout=60)[1]
if intp.returncode != 1 or "serving" in said or in_use not in said:
    sys.exit(f"port taken: exit {intp.returncode}, {said!r}")
taken.close()

intp = serve(port)
try:
    while "serving" not in (said := intp.stderr.readline()):
        if not said:
            sys.exit(f"exit {intp.wait()} and never serving")
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=60)
    conn.request("GET", "/metrics")
    if b"intp_build_info" not in conn.getresponse().read():
        sys.exit("serving, but without the metrics")
finally:
    intp.send_signal(signal.SIGTERM)
sys.exit(intp.wait(timeout=60))
