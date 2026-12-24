#!/usr/bin/env python3
"""Provision the simulated stock monitor over BLE, the way the Qingping app / bitrate16 does.

Simulator tool. It connects to stock's Qingping provisioning GATT service
(22210000-554a-4546-5542-46534450464d) through the virtual controller that tools/btvirt.sh
registers (hci3), and writes the four provisioning commands so stock joins Wi-Fi and a private
MQTT broker. That is the real "Private Access" path; here it points the monitor at the
simulator's open AP (CGDN1-Sim) and a broker reachable from the guest at 10.0.2.2.

Protocol (bitrate16/qingping): each command is <len+1><type><data> written in 20-byte chunks
with ATT Write Command (no response).
  Wi-Fi    char 0000000d  type 0x01  data '"<ssid>","<password>"'
  token    char 00000001  type 0x01 then 0x02  data <16 bytes>
  MQTT     char 00000001  type 0x17  data '<host> <port> <login> <password>'
  topics   char 00000001  type 0x18  data '<client_id> <read_topic> <write_topic>'

    sim_ble_provision.py --mac 00:AA:01:01:00:42 [options]

Works on a real unit too (pass the PC's adapter, e.g. --adapter hci0, and your network, broker
and topics). Without --mac it takes the first device advertising Qingping's provisioning service
data (0xFDCD) or a name containing "Air Monitor"; the unit advertises only in pairing mode.
"""
import argparse
import asyncio

from bleak import BleakClient, BleakScanner

SERVICE = "22210000-554a-4546-5542-46534450464d"
WIFI_CHAR = "0000000d-0000-1000-8000-00805f9b34fb"
MQTT_CHAR = "00000001-0000-1000-8000-00805f9b34fb"


def packet(ptype: int, data: bytes | None) -> bytes:
    body = data or b""
    return bytes([len(body) + 1, ptype]) + body


def chunks(b: bytes, n: int = 20):
    return [b[i:i + n] for i in range(0, len(b), n)]


async def write_cmd(client, char, ptype, data, verbose):
    # char is a resolved BleakGATTCharacteristic (several chars share a short UUID across
    # services, so resolve by handle inside the Qingping service, not by UUID string).
    pkt = packet(ptype, data)
    if verbose:
        print(f"  write {char.uuid[:8]} (handle {char.handle}) type 0x{ptype:02x}: {pkt.hex()}")
    for ch in chunks(pkt):
        await client.write_gatt_char(char, ch, response=False)
        await asyncio.sleep(0.05)


FDCD = "0000fdcd-0000-1000-8000-00805f9b34fb"


def is_monitor(dev, adv) -> bool:
    name = dev.name or adv.local_name or ""
    return "Air Monitor" in name or FDCD in adv.service_data


async def run(a):
    if a.mac:
        print(f"scanning on {a.adapter} for {a.mac} ...")
        dev = await BleakScanner.find_device_by_address(a.mac, timeout=a.scan_timeout, adapter=a.adapter)
    else:
        print(f"scanning on {a.adapter} for a Qingping Air Monitor in pairing mode ...")
        dev = await BleakScanner.find_device_by_filter(is_monitor, timeout=a.scan_timeout, adapter=a.adapter)
    if dev is None:
        raise SystemExit(f"{a.mac or 'monitor'} not found on {a.adapter} (is it in pairing mode and advertising?)")
    print(f"found {dev.address} {dev.name or ''}")
    print(f"connecting to {dev.address} ...")
    async with BleakClient(dev, adapter=a.adapter, timeout=20) as client:
        print("connected; provisioning")
        svc = client.services.get_service(SERVICE)
        if svc is None:
            raise SystemExit(f"Qingping service {SERVICE} not found")
        wifi = next(c for c in svc.characteristics if c.uuid == WIFI_CHAR)
        mqtt = next(c for c in svc.characteristics if c.uuid == MQTT_CHAR)
        await asyncio.sleep(1)
        await write_cmd(client, wifi, 0x01, f'"{a.wifi_ssid}","{a.wifi_password}"'.encode(), a.verbose)
        await asyncio.sleep(1)
        token = bytes.fromhex(a.link_token)
        if len(token) != 16:
            raise SystemExit("link token must be 16 bytes (32 hex chars)")
        await write_cmd(client, mqtt, 0x01, token, a.verbose)
        await write_cmd(client, mqtt, 0x02, token, a.verbose)
        await asyncio.sleep(1)
        conn = f"{a.mqtt_host} {a.mqtt_port} {a.mqtt_login} {a.mqtt_password}"
        await write_cmd(client, mqtt, 0x17, conn.encode(), a.verbose)
        await asyncio.sleep(1)
        topics = f"{a.mqtt_client} {a.mqtt_read} {a.mqtt_write}"
        await write_cmd(client, mqtt, 0x18, topics.encode(), a.verbose)
        await asyncio.sleep(1)
        print("provisioning written; the monitor should join Wi-Fi and the broker now")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mac", help="device address (sim: 00:AA:01:01:00:42); default: find by advertisement")
    ap.add_argument("--adapter", default="hci3", help="the virtual controller (tools/btvirt.sh status)")
    ap.add_argument("--wifi-ssid", default="CGDN1-Sim")
    ap.add_argument("--wifi-password", default="")
    ap.add_argument("--link-token", default="00112233445566778899aabbccddeeff")
    ap.add_argument("--mqtt-host", default="10.0.2.2", help="broker as seen from the guest")
    ap.add_argument("--mqtt-port", type=int, default=1883)
    ap.add_argument("--mqtt-login", default="qingping")
    ap.add_argument("--mqtt-password", default="qingping")
    ap.add_argument("--mqtt-client", default="cgdn1-sim")
    ap.add_argument("--mqtt-read", default="qingping/SIM/down", help="topic the monitor reads")
    ap.add_argument("--mqtt-write", default="qingping/SIM/up", help="topic the monitor writes")
    ap.add_argument("--scan-timeout", type=float, default=15)
    ap.add_argument("--verbose", action="store_true")
    asyncio.run(run(ap.parse_args()))


if __name__ == "__main__":
    main()
