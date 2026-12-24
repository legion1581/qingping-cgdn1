#!/usr/bin/env python3
"""Receive a flash dump from the CGDN1 reader (reader/main/reader_main.c) over TCP.

Run it on the PC the reader streams to (the simulator reaches the host at 10.0.2.2; a real unit
reaches your LAN IP). It accepts one connection, reads the header, the flash bytes and the CRC
trailer, checks the CRC, writes the image, and — with --expect — compares it byte for byte to a
reference (the simulator's own flash, to prove the dump is faithful).

Only when the CRC matches and the file is safely on disk does it answer "OK"; on that, the
reader switches the unit back to its stock firmware and restarts. Without the OK the reader
keeps retrying (run this again), and returns to stock by itself after 15 minutes.

    dump_receiver.py [--port 8071] [--out dump.bin] [--expect FLASH.bin]
"""
import argparse
import os
import socket
import struct
import sys
import zlib

MAGIC = b"CGDN1DMP"


def recv_exact(conn, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = conn.recv(min(65536, n - len(buf)))
        if not chunk:
            raise EOFError(f"connection closed after {len(buf)}/{n} bytes")
        buf += chunk
    return bytes(buf)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8071)
    ap.add_argument("--out", default="dump.bin")
    ap.add_argument("--expect")
    ap.add_argument("--host", default="0.0.0.0")
    a = ap.parse_args()

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((a.host, a.port))
    srv.listen(1)
    print(f"listening on {a.host}:{a.port} for the reader's dump ...", flush=True)
    conn, peer = srv.accept()
    print(f"connection from {peer[0]}:{peer[1]}", flush=True)

    hdr = recv_exact(conn, 16)
    if hdr[:8] != MAGIC:
        sys.exit(f"bad magic {hdr[:8]!r}")
    size, = struct.unpack_from("<I", hdr, 12)
    print(f"header ok, flash size {size} (0x{size:x}); receiving ...", flush=True)
    data = recv_exact(conn, size)
    dev_crc, = struct.unpack("<I", recv_exact(conn, 4))

    host_crc = zlib.crc32(data) & 0xFFFFFFFF
    print(f"crc32 device {dev_crc:08x}  host {host_crc:08x}  {'OK' if dev_crc == host_crc else 'MISMATCH'}")
    ok = dev_crc == host_crc
    if ok:
        with open(a.out, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        print(f"wrote {a.out} ({len(data)} bytes)")
        conn.sendall(b"OK")
        print("confirmed to the reader; it returns the unit to stock")
    else:
        bad = a.out + ".bad"
        open(bad, "wb").write(data)
        print(f"not confirmed (kept as {bad}); the reader will retry")
    conn.shutdown(socket.SHUT_WR)
    conn.close()

    if a.expect:
        ref = open(a.expect, "rb").read()
        if len(ref) != len(data):
            print(f"size differs from {a.expect}: {len(data)} vs {len(ref)}")
            ok = False
        else:
            diffs = [i for i in range(len(ref)) if ref[i] != data[i]]
            if not diffs:
                print(f"byte-for-byte identical to {a.expect}")
            else:
                print(f"{len(diffs)} bytes differ from {a.expect}; first at 0x{diffs[0]:06x}")
                ok = False
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
