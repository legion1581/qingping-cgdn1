#!/usr/bin/env python3
"""Push a firmware update to a CGDN1 running our firmware, over the network (no browser).

Uploads the image to the device's /api/ota (HTTP, port 80), which writes it to the other OTA
slot, checks it and restarts into it. Then waits for the device to come back and confirms it
runs the new version from the other slot.

    ota_push.py HOST IMAGE.bin [--password PASS] [--force] [--no-wait]

HOST      airmonitor-xxxx.local, an IP, or host:port (the simulator: 127.0.0.1:18080).
IMAGE     cgdn1.bin / cgdn1-release.bin (the .ota.bin with the 4-byte CRC trailer works too).
--password  the admin password if one is set (user "admin"); or CGDN1_ADMIN_PASS in the env.
--force   install an image that is not our firmware or the reader (the device refuses otherwise).

Exit status 0 only when the device came back on the new version.
"""
import argparse
import base64
import gzip
import http.client
import json
import os
import struct
import sys
import time


def app_desc(image: bytes):
    # ESP32 app image: 24-byte header, 8-byte segment header, then esp_app_desc_t
    # (magic, secure_version, 2 reserved, version[32], project_name[32], ...).
    if len(image) < 256 or image[0] != 0xE9 or struct.unpack_from("<I", image, 32)[0] != 0xABCD5432:
        return None
    s = lambda o: image[o:o + 32].split(b"\0")[0].decode(errors="replace")
    return {"version": s(48), "project": s(80)}


def split_host(host):
    if ":" in host:
        h, p = host.rsplit(":", 1)
        return h, int(p)
    return host, 80


def request(host, method, path, body=None, headers=None, timeout=10):
    h, p = split_host(host)
    c = http.client.HTTPConnection(h, p, timeout=timeout)
    c.request(method, path, body=body, headers=headers or {})
    r = c.getresponse()
    data = r.read()
    c.close()
    return r.status, data


def state(host):
    status, data = request(host, "GET", "/api/state", timeout=5)
    if status != 200:
        raise OSError(f"HTTP {status}")
    return json.loads(data)["firmware"]


def upload(host, image, auth, force):
    h, p = split_host(host)
    c = http.client.HTTPConnection(h, p, timeout=600)
    c.putrequest("POST", "/api/ota" + ("?force=1" if force else ""))
    c.putheader("Content-Type", "application/octet-stream")
    c.putheader("Content-Length", str(len(image)))
    if auth:
        c.putheader("Authorization", auth)
    c.endheaders()
    sent, step, t0 = 0, 16384, time.time()
    try:
        while sent < len(image):
            c.send(image[sent:sent + step])
            sent += min(step, len(image) - sent)
            print(f"\r  upload {sent * 100 // len(image):3d} %  {sent // 1024} KB", end="", flush=True)
    except OSError as e:
        print()
        # The device may have refused early (wrong image, auth) and closed: read its answer.
        try:
            r = c.getresponse()
            return r.status, r.read()
        except Exception:
            raise SystemExit(f"upload failed after {sent} bytes: {e}")
    print(f"  ({time.time() - t0:.1f} s)")
    r = c.getresponse()
    return r.status, r.read()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host")
    ap.add_argument("image")
    ap.add_argument("--password", default=os.environ.get("CGDN1_ADMIN_PASS", ""))
    ap.add_argument("--force", action="store_true")
    ap.add_argument("--no-wait", action="store_true")
    ap.add_argument("--wait-s", type=int, default=120)
    a = ap.parse_args()

    image = open(a.image, "rb").read()
    # A gzipped image (.bin.gz) goes up as it is; the device unpacks it (0.3.1+).
    d = app_desc(gzip.decompress(image) if image[:2] == b"\x1f\x8b" else image)
    if d is None:
        sys.exit(f"{a.image}: not an ESP32 application image")
    print(f"image: {d['project']} {d['version']} ({len(image)} bytes)")

    before = state(a.host)
    print(f"device: {before['version']} in {before['partition']}, up {before['uptime_s']} s")

    auth = None
    if a.password:
        auth = "Basic " + base64.b64encode(f"admin:{a.password}".encode()).decode()
    status, body = upload(a.host, image, auth, a.force)
    try:
        msg = json.loads(body).get("message", body.decode(errors="replace"))
    except ValueError:
        msg = body.decode(errors="replace")
    if status != 200:
        sys.exit(f"device refused the update (HTTP {status}): {msg}")
    print(f"device: {msg}")
    if a.no_wait:
        return

    print("waiting for it to restart ...", end="", flush=True)
    time.sleep(3)
    deadline = time.time() + a.wait_s
    while time.time() < deadline:
        try:
            after = state(a.host)
            if after["partition"] != before["partition"] or after["uptime_s"] < before["uptime_s"]:
                break
        except (OSError, ValueError, http.client.HTTPException):
            pass
        print(".", end="", flush=True)
        time.sleep(2)
    else:
        sys.exit(f"\nno answer from {a.host} within {a.wait_s} s")
    print()
    ok = after["version"] == d["version"] and after["partition"] != before["partition"]
    print(f"device: {after['version']} in {after['partition']} -> {'OK' if ok else 'NOT the pushed image'}")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
