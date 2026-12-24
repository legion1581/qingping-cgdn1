#!/usr/bin/env python3
"""Checks HomeKit pair setup up to M4 against an accessory, as an iPhone does it first.

  tools/hap_pair_check.py HOST [--port 5556] --code 123-45-678 [--method 1|0]

Method 1 ("pair setup with auth", what the Home app uses when the accessory advertises ff=1):
M4 must carry the MFi coprocessor's signature and certificate, encrypted with the pair setup
session key. The script decrypts them, checks the ECDSA signature over the HKDF challenge with
the public key from the certificate and prints the certificate's subject. Method 0: plain
(uncertified) pair setup. It stops after M4, so nothing gets paired; the accessory just sees an
aborted pairing attempt. An accessory that is already paired answers M2 with "Unavailable".

Needs: python3-cryptography.
"""
import argparse
import hashlib
import hmac
import os
import socket
import sys

from cryptography import x509
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import encode_dss_signature
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.serialization import pkcs7

N_HEX = (
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DD"
    "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
    "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
    "83655D23DCA3AD961C62F356208552BB9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
    "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF6955817183995497CEA956AE515D2261898FA0510"
    "15728E5A8AAAC42DAD33170D04507A33A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
    "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864D87602733EC86A64521F2B18177B200C"
    "BBE117577A615D6C770988C0BAD946E208E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF")
N = int(N_HEX, 16)
G = 5
NLEN = 384
H = lambda *a: hashlib.sha512(b"".join(a)).digest()
i2b = lambda i, n=None: i.to_bytes(n if n else (i.bit_length() + 7) // 8, "big")
b2i = lambda b: int.from_bytes(b, "big")

TLV_METHOD, TLV_SALT, TLV_PUBKEY, TLV_PROOF, TLV_ENC, TLV_STATE, TLV_ERROR = 0, 2, 3, 4, 5, 6, 7
TLV_CERT, TLV_SIG = 9, 10
ERRORS = {1: "Unknown", 2: "Authentication (wrong code)", 3: "Backoff", 4: "MaxPeers", 5: "MaxTries",
          6: "Unavailable (already paired)", 7: "Busy"}


def tlv(*items):
    out = b""
    for t, v in items:
        if not v:
            out += bytes([t, 0])
        for i in range(0, len(v), 255):
            c = v[i:i + 255]
            out += bytes([t, len(c)]) + c
    return out


def untlv(b):
    d, i, last = {}, 0, None
    while i + 2 <= len(b):
        t, n = b[i], b[i + 1]
        v = b[i + 2:i + 2 + n]
        d[t] = d[t] + v if t == last and t in d else v
        last, i = t, i + 2 + n
    return d


def hkdf(salt, ikm, info, n):
    prk = hmac.new(salt, ikm, hashlib.sha512).digest()
    return hmac.new(prk, info + b"\x01", hashlib.sha512).digest()[:n]


class Http:
    def __init__(self, host, port):
        self.s = socket.create_connection((host, port), timeout=30)
        self.host = host

    def post(self, body):
        req = (f"POST /pair-setup HTTP/1.1\r\nHost: {self.host}\r\nContent-Type: application/pairing+tlv8\r\n"
               f"Content-Length: {len(body)}\r\n\r\n").encode() + body
        self.s.sendall(req)
        buf = b""
        while b"\r\n\r\n" not in buf:
            buf += self.s.recv(4096)
        head, rest = buf.split(b"\r\n\r\n", 1)
        n = 0
        for line in head.split(b"\r\n")[1:]:
            k, _, v = line.partition(b":")
            if k.strip().lower() == b"content-length":
                n = int(v)
        while len(rest) < n:
            rest += self.s.recv(4096)
        return untlv(rest[:n])


def check_error(d, step):
    if TLV_ERROR in d:
        e = d[TLV_ERROR][0]
        sys.exit(f"{step}: accessory error {e} {ERRORS.get(e, '')}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("host")
    ap.add_argument("--port", type=int, default=5556)
    ap.add_argument("--code", required=True)
    ap.add_argument("--method", type=int, default=1)
    a = ap.parse_args()
    code = a.code.replace("-", "")
    code = f"{code[:3]}-{code[3:5]}-{code[5:]}"

    c = Http(a.host, a.port)
    d = c.post(tlv((TLV_STATE, b"\x01"), (TLV_METHOD, bytes([a.method]))))
    check_error(d, "M2")
    salt, B = d[TLV_SALT], b2i(d[TLV_PUBKEY])
    print(f"M2: salt {len(salt)} B, server key {len(d[TLV_PUBKEY])} B")

    a_priv = b2i(os.urandom(32))
    A = pow(G, a_priv, N)
    k = b2i(H(i2b(N), i2b(G, NLEN)))
    u = b2i(H(i2b(A, NLEN), i2b(B, NLEN)))
    x = b2i(H(salt, H(b"Pair-Setup:" + code.encode())))
    S = pow((B - k * pow(G, x, N)) % N, a_priv + u * x, N)
    K = H(i2b(S))
    hn, hg = H(i2b(N)), H(i2b(G))
    M1 = H(bytes(p ^ q for p, q in zip(hn, hg)), H(b"Pair-Setup"), salt, i2b(A), i2b(B), K)
    d = c.post(tlv((TLV_STATE, b"\x03"), (TLV_PUBKEY, i2b(A)), (TLV_PROOF, M1)))
    check_error(d, "M4")
    if d.get(TLV_PROOF) != H(i2b(A), M1, K):
        sys.exit("M4: accessory proof does not verify")
    print("M4: SRP proofs verified (setup code correct)")

    if TLV_ENC not in d:
        print("M4: no EncryptedData: plain pair setup, the Home app shows 'Uncertified Accessory'")
        return 0 if a.method == 0 else 1
    key = hkdf(b"Pair-Setup-Encrypt-Salt", K, b"Pair-Setup-Encrypt-Info", 32)
    sub = untlv(ChaCha20Poly1305(key).decrypt(b"\0" * 4 + b"PS-Msg04", d[TLV_ENC], None))
    sig, cert = sub.get(TLV_SIG, b""), sub.get(TLV_CERT, b"")
    print(f"M4: MFi signature {len(sig)} B, certificate {len(cert)} B")
    challenge = hkdf(b"MFi-Pair-Setup-Salt", K, b"MFi-Pair-Setup-Info", 32)
    certs = pkcs7.load_der_pkcs7_certificates(cert)
    leaf = certs[0]
    print(f"certificate: subject {leaf.subject.rfc4514_string()}")
    print(f"             issuer  {leaf.issuer.rfc4514_string()}")
    print(f"             valid   {leaf.not_valid_before} .. {leaf.not_valid_after}")
    pub = leaf.public_key()
    if not isinstance(pub, ec.EllipticCurvePublicKey) or len(sig) != 64:
        sys.exit(f"unexpected key {type(pub).__name__} / signature length {len(sig)} (2.0C coprocessor?)")
    der = encode_dss_signature(b2i(sig[:32]), b2i(sig[32:]))
    pub.verify(der, challenge, ec.ECDSA(hashes.SHA256()))
    print("MFi signature over the pair setup challenge VERIFIES with the certificate's key")
    return 0


if __name__ == "__main__":
    sys.exit(main())
