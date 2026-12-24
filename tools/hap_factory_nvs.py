#!/usr/bin/env python3
"""HomeKit setup info for the simulator's factory_nvs partition (stock firmware only).

The stock firmware's esp-homekit-sdk reads its accessory setup info from the
`factory_nvs` partition (0x3F3000), namespace `hap_setup`:

    setup_id        4 ASCII characters (blob)
    setup_salt      16 bytes (blob)
    setup_verifier  SRP-6a verifier of the setup code, 384 bytes (blob)

On a real unit these are per-device secrets written at the factory. Public dumps
have the partition erased; stock then logs "Setup ID absent", "Accessory Setup init
failed" and dereferences a NULL pointer, rebooting every few seconds. This writes
placeholder values that match the setup payload the firmware itself prints,
X-HM://002LETYN1ES32 (setup code 111-22-333, setup ID ES32), with a real SRP
verifier (RFC 5054 3072-bit group, SHA-512, user "Pair-Setup"), so the data is
self-consistent. Simulator only: never flash an image carrying it.

    hap_factory_nvs.py OUT.csv [--code 111-22-333] [--setup-id ES32]

The CSV is for IDF's NVS partition generator:
    python -m esp_idf_nvs_partition_gen generate OUT.csv factory_nvs.bin 0x4000
"""
import argparse
import hashlib

# RFC 5054 3072-bit group, generator 5 (HAP pairing).
N_HEX = (
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A0879"
    "8E3404DDEF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B"
    "0BFF5CB6F406B7EDEE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF0598DA4836"
    "1C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB9ED529077096966D670C354E4ABC9804"
    "F1746C08CA18217C32905E462E36CE3BE39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF6"
    "955817183995497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33A85521ABDF1CBA64"
    "ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7ABF5AE8CDB0933D71E8C94E04A25619DCEE3D226"
    "1AD2EE6BF12FFA06D98A0864D87602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E2"
    "08E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF"
)
N = int(N_HEX, 16)
G = 5
N_BYTES = 384


def verifier(code: str, salt: bytes) -> bytes:
    inner = hashlib.sha512(b"Pair-Setup:" + code.encode()).digest()
    x = int.from_bytes(hashlib.sha512(salt + inner).digest(), "big")
    return pow(G, x, N).to_bytes(N_BYTES, "big")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("csv")
    ap.add_argument("--code", default="111-22-333")
    ap.add_argument("--setup-id", default="ES32")
    a = ap.parse_args()
    if len(a.setup_id) != 4:
        raise SystemExit("setup id: 4 characters")
    # Fixed salt: the simulator image stays reproducible (and it is not a secret here).
    salt = hashlib.sha256(b"cgdn1-sim-hap-salt").digest()[:16]
    v = verifier(a.code, salt)
    with open(a.csv, "w") as f:
        f.write("key,type,encoding,value\n")
        f.write("hap_setup,namespace,,\n")
        f.write(f"setup_id,data,hex2bin,{a.setup_id.encode().hex()}\n")
        f.write(f"setup_salt,data,hex2bin,{salt.hex()}\n")
        f.write(f"setup_verifier,data,hex2bin,{v.hex()}\n")


if __name__ == "__main__":
    main()
