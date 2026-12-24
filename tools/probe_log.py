#!/usr/bin/env python3
"""Receive the trial build's log (firmware/main/probe.c) and keep it.

The trial build streams every log line over TCP once its Wi-Fi is up, starting with the lines
from before. This listens, prints each line with the PC's time, appends it to a log file, and
accepts reconnects (the unit reconnects if the stream drops). When a connection ends it prints
the start-up steps it saw and whether the trial ended normally.

    python3 tools/probe_log.py [--port 8073] [--log probe.log]
"""
import argparse
import datetime
import re
import socket
import sys

# The trial logs at least every 30 s (status) and the sensors every 10 s; a reset or power loss
# sends no TCP close, so silence this long means the unit is gone.
IDLE_S = 45

STEP_START = re.compile(r"\bstep (\S+): start")
STEP_DONE = re.compile(r"probe: step (\S+): (done in \d+ ms.*|running.*)")


def summary(lines):
    started, done = [], {}
    for l in lines:
        m = STEP_START.search(l)
        if m and m.group(1) not in started:
            started.append(m.group(1))
        m = STEP_DONE.search(l)
        if m:
            done[m.group(1)] = m.group(2)
    out = ["--- start-up steps seen in this connection:"]
    for s in started:
        out.append(f"    {s:<11} {done.get(s, 'STARTED, NOT FINISHED')}")
    if any("trial over" in l for l in lines):
        out.append("--- trial ended normally (restart into the other slot)")
    elif any("NO WAY BACK" in l for l in lines):
        out.append("--- WARNING: the unit reported no way back to the other slot")
    else:
        out.append("--- connection ended before the trial's end: reset, power loss or network")
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, default=8073)
    ap.add_argument("--log", default="probe.log")
    args = ap.parse_args()
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", args.port))
    srv.listen(1)
    print(f"probe_log: listening on :{args.port}, appending to {args.log}", flush=True)
    with open(args.log, "a", buffering=1) as f:
        while True:
            conn, peer = srv.accept()
            stamp = datetime.datetime.now().strftime("%H:%M:%S")
            head = f"=== {stamp} connection from {peer[0]}"
            print(head, flush=True)
            f.write(head + "\n")
            seen, buf = [], b""
            conn.settimeout(IDLE_S)
            try:
                while True:
                    data = conn.recv(4096)
                    if not data:
                        break
                    buf += data
                    while b"\n" in buf:
                        raw, buf = buf.split(b"\n", 1)
                        line = raw.decode("utf-8", "replace").rstrip("\r")
                        out = f"{datetime.datetime.now().strftime('%H:%M:%S')} {line}"
                        print(out, flush=True)
                        f.write(out + "\n")
                        seen.append(line)
            except socket.timeout:
                msg = f"=== no data for {IDLE_S} s: the unit restarted, lost power or lost Wi-Fi"
                print(msg, flush=True)
                f.write(msg + "\n")
            except OSError as e:
                print(f"=== connection error: {e}", flush=True)
            conn.close()
            for l in summary(seen) + [f"=== {datetime.datetime.now():%H:%M:%S} connection closed"]:
                print(l, flush=True)
                f.write(l + "\n")


if __name__ == "__main__":
    sys.exit(main())
