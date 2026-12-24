#!/usr/bin/env python3
"""Minimal MQTT broker + HTTP server + type-23 OTA push, for the simulator.

Stands in for the "your PC on the LAN" side of the stock type-23 OTA, with no system broker to
install. It:
  - serves an image over HTTP (default :8070),
  - runs a bare MQTT 3.1.1 broker (default :1883) the simulated monitor connects to after BLE
    provisioning (tools/sim_ble_provision.py),
  - when the monitor subscribes to its "down" topic, publishes
    {"type":"23","url":"http://<url-host>:<http-port>/<image>","ota_type":1},
  - logs the monitor's "up" messages (type 13 hello with sw_version, type 24 OTA status).

The monitor reaches this host at 10.0.2.2 under QEMU user networking, so bind locally and use
--url-host 10.0.2.2 in the pushed URL.

    sim_mqtt_ota.py --image reader.ota.bin [--down qingping/SIM/down] [--up qingping/SIM/up]
"""
import argparse
import json
import os
import socket
import struct
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

STATE = {"down": None, "up": None, "image": None, "pushed_ok": False, "got_status": []}


# ---- MQTT 3.1.1, only what the monitor uses -------------------------------------------------
def read_varint(sock):
    mult, val = 1, 0
    while True:
        b = sock.recv(1)
        if not b:
            return None
        val += (b[0] & 0x7F) * mult
        if not (b[0] & 0x80):
            return val
        mult *= 128


def encode_varint(n):
    out = b""
    while True:
        d = n % 128
        n //= 128
        out += bytes([d | (0x80 if n else 0)])
        if not n:
            return out


def mqtt_publish(topic, payload):
    body = struct.pack(">H", len(topic)) + topic.encode() + payload  # QoS 0, no packet id
    return bytes([0x30]) + encode_varint(len(body)) + body


def handle_client(sock, addr, pushafter):
    print(f"{time.strftime('%T')} MQTT  client {addr[0]}:{addr[1]} connected")
    subscribed = set()

    def pump_push():
        # Publish the type-23 once the monitor subscribes to its down topic, or after a timeout
        # even if we did not see the subscribe. Resend a few times: a single publish can be
        # missed while the monitor is still setting up its subscription.
        for _ in range(int(pushafter * 10)):
            if STATE["down"] in subscribed:
                break
            time.sleep(0.1)
        time.sleep(0.5)
        msg = {"type": "23", "url": STATE["url"], "ota_type": 1}
        for n in range(5):
            if STATE["pushed_ok"]:
                return
            print(f"{time.strftime('%T')} MQTT  -> {STATE['down']}  (try {n + 1})  {json.dumps(msg)}")
            try:
                sock.sendall(mqtt_publish(STATE["down"], json.dumps(msg).encode()))
            except OSError:
                return
            time.sleep(6)

    try:
        while True:
            h = sock.recv(1)
            if not h:
                break
            ptype = h[0] >> 4
            rem = read_varint(sock)
            if rem is None:
                break
            body = b""
            while len(body) < rem:
                chunk = sock.recv(rem - len(body))
                if not chunk:
                    break
                body += chunk
            if ptype == 1:  # CONNECT
                sock.sendall(b"\x20\x02\x00\x00")  # CONNACK accepted
                threading.Thread(target=pump_push, daemon=True).start()
            elif ptype == 12:  # PINGREQ
                sock.sendall(b"\xd0\x00")  # PINGRESP
            elif ptype == 8:  # SUBSCRIBE
                pid = body[:2]
                i, codes = 2, b""
                while i < len(body):
                    tlen = struct.unpack(">H", body[i:i + 2])[0]
                    topic = body[i + 2:i + 2 + tlen].decode(errors="replace")
                    i += 2 + tlen + 1  # skip requested qos
                    subscribed.add(topic)
                    codes += b"\x00"
                    print(f"{time.strftime('%T')} MQTT  <- SUBSCRIBE {topic}")
                sock.sendall(b"\x90" + encode_varint(len(pid + codes)) + pid + codes)
            elif ptype == 3:  # PUBLISH from the monitor
                qos = (h[0] >> 1) & 3
                tlen = struct.unpack(">H", body[:2])[0]
                topic = body[2:2 + tlen].decode(errors="replace")
                off = 2 + tlen
                if qos:
                    pid = body[off:off + 2]
                    off += 2
                    sock.sendall(b"\x40\x02" + pid)  # PUBACK
                payload = body[off:]
                try:
                    d = json.loads(payload)
                    t = str(d.get("type"))
                    extra = f"  sw_version={d.get('sw_version')}" if t == "13" else ""
                    if t == "24":
                        STATE["got_status"].append(d)
                    print(f"{time.strftime('%T')} MQTT  <- {topic}  type {t}{extra}  {payload[:120].decode(errors='replace')}")
                except ValueError:
                    print(f"{time.strftime('%T')} MQTT  <- {topic}  {payload[:80]!r}")
            elif ptype == 14:  # DISCONNECT
                break
    except OSError as e:
        print(f"{time.strftime('%T')} MQTT  client error: {e}")
    finally:
        sock.close()
        print(f"{time.strftime('%T')} MQTT  client {addr[0]}:{addr[1]} gone")


def broker(host, port, pushafter):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((host, port))
    srv.listen(5)
    print(f"MQTT broker on {host}:{port}")
    while True:
        sock, addr = srv.accept()
        threading.Thread(target=handle_client, args=(sock, addr, pushafter), daemon=True).start()


# ---- HTTP file server ----------------------------------------------------------------------
class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        data = STATE["image"]
        STATE["pushed_ok"] = True
        print(f"{time.strftime('%T')} HTTP  GET {self.path} from {self.client_address[0]} ({len(data)} bytes)")
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *a):
        pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--host", default="127.0.0.1", help="bind address (guest reaches it at 10.0.2.2)")
    ap.add_argument("--url-host", default="10.0.2.2", help="host in the pushed URL (as the guest sees us)")
    ap.add_argument("--mqtt-port", type=int, default=1883)
    ap.add_argument("--http-port", type=int, default=8070)
    ap.add_argument("--down", default="qingping/SIM/down")
    ap.add_argument("--up", default="qingping/SIM/up")
    ap.add_argument("--push-after", type=float, default=10, help="seconds to wait for the down subscribe")
    a = ap.parse_args()

    STATE.update(down=a.down, up=a.up, image=open(a.image, "rb").read())
    name = os.path.basename(a.image)
    STATE["url"] = f"http://{a.url_host}:{a.http_port}/{name}"
    print(f"image {a.image} ({len(STATE['image'])} bytes); will push url {STATE['url']}")

    httpd = ThreadingHTTPServer((a.host, a.http_port), Handler)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    print(f"HTTP server on {a.host}:{a.http_port}")
    broker(a.host, a.mqtt_port, a.push_after)


if __name__ == "__main__":
    main()
