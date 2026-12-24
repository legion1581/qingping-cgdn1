#!/usr/bin/env python3
"""Pair with the firmware's HomeKit accessory and read it, without mDNS (simulator).

QEMU user networking does not carry mDNS, so this talks HAP straight to a forwarded port
(the bridge forwards guest :5556 to 127.0.0.1:5556). Uses aiohomekit, the HomeKit controller
library Home Assistant uses: SRP pair-setup with the setup code, pair-verify, then
/accessories, characteristic reads, an event subscription and identify.

    pip install aiohomekit
    tools/sim_hap_test.py --code 281-40-104 [--host 127.0.0.1 --port 5556] [--keep]

Without --keep the pairing is removed at the end, so the accessory is unpaired again.
"""
import argparse
import asyncio
import json

from aiohomekit.characteristic_cache import CharacteristicCacheMemory
from aiohomekit.controller.ip.discovery import IpDiscovery
from aiohomekit.model import Categories
from aiohomekit.model.feature_flags import FeatureFlags
from aiohomekit.model.status_flags import StatusFlags
from aiohomekit.zeroconf import HomeKitService

NAMES = {  # short HAP characteristic type -> name, for the ones the firmware exposes
    "11": "Current Temperature", "10": "Current Relative Humidity", "92": "CO2 Detected",
    "93": "CO2 Level", "94": "CO2 Peak Level", "95": "Air Quality", "C6": "PM2.5 Density",
    "C7": "PM10 Density", "68": "Battery Level", "8F": "Charging State", "79": "Status Low Battery",
    "23": "Name", "20": "Manufacturer", "21": "Model", "30": "Serial Number", "52": "Firmware Revision",
}


class Controller:
    """The bits of aiohomekit's controller a pairing touches."""

    def __init__(self):
        self._char_cache = CharacteristicCacheMemory()
        self._async_zeroconf_instance = None
        self.pairings = {}


def short(t):
    t = t.upper()
    return t.split("-")[0].lstrip("0") if t.endswith("0000-1000-8000-0026BB765291") else t


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5556)
    ap.add_argument("--code", required=True, help="setup code, e.g. 281-40-104")
    ap.add_argument("--keep", action="store_true", help="keep the pairing")
    a = ap.parse_args()

    desc = HomeKitService(
        name="cgdn1", id="00:00:00:00:00:00", model="CGDN1", feature_flags=FeatureFlags(0),
        status_flags=StatusFlags.UNPAIRED, config_num=1, state_num=1, category=Categories.SENSOR,
        protocol_version="1.1", type="_hap._tcp.local.", address=a.host, addresses=[a.host], port=a.port)
    ctl = Controller()
    disc = IpDiscovery(ctl, desc)
    print(f"pair-setup with {a.host}:{a.port}, code {a.code}")
    finish = await disc.async_start_pairing("sim-test")
    pairing = await finish(a.code)
    await disc.close()
    print(f"paired: accessory id {pairing.pairing_data['AccessoryPairingID']}")

    accs = await pairing.list_accessories_and_characteristics()
    reads = {}
    for acc in accs:
        for svc in acc["services"]:
            print(f"service {short(svc['type'])}")
            for ch in svc["characteristics"]:
                n = NAMES.get(short(ch["type"]))
                if n:
                    print(f"    {n:26s} = {ch.get('value')!r}")
                    if "ev" in ch.get("perms", []):
                        reads[(acc["aid"], ch["iid"])] = n
    vals = await pairing.get_characteristics(list(reads))
    print("fresh read:", json.dumps({reads[k]: v.get("value") for k, v in vals.items()}))

    events = []
    pairing.dispatcher_connect(lambda data: events.append(data))
    await pairing.subscribe(list(reads))
    print("subscribed to", len(reads), "characteristics; waiting 15 s for events ...")
    await asyncio.sleep(15)
    print(f"events received: {len(events)}", (json.dumps({reads.get(k, str(k)): v.get('value') for k, v in events[-1].items()}) if events else ""))

    await pairing.identify()
    print("identify sent")
    pairings = await pairing.list_pairings()
    print("controllers paired:", len(pairings))
    if not a.keep:
        await pairing.remove_pairing(pairing.pairing_data["iOSPairingId"])
        print("pairing removed")
    await pairing.close()


if __name__ == "__main__":
    asyncio.run(main())
