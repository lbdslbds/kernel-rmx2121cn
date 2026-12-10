#!/usr/bin/env python3
"""Recover one repeated USB register snapshot from one OEM console capture."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import struct
import zlib

from decode_port import decode

PREFIX = b"RMX618USB1:"
KEYS = "mac_present id sub cap reset dev dev_rst sts1 sts2 otg u2 acr1 acr5 acr6 dtm0 dtm1 phya1 epinfo power devctl".split()
WIDTH = (len(KEYS) + 1) * 8


def valid(frame):
    return (re.fullmatch(rb"[0-9a-f]{168}", frame) is not None and
            zlib.crc32(frame[:-8]) == int(frame[-8:], 16))


def frames(data):
    # A damaged ring can be rotated, and line delimiters can have flipped bits.
    # Search bytes directly, limiting the tolerated damage to the fixed prefix.
    width = len(PREFIX)
    signature = int.from_bytes(PREFIX, "big")
    if len(data) < width + WIDTH:
        return []
    ring = data + data[:width + WIDTH - 1]
    result = []
    pos = 0
    while pos < len(data):
        bits = int.from_bytes(ring[pos:pos + width], "big") ^ signature
        if bits.bit_count() <= 10:
            result.append(ring[pos + width:pos + width + WIDTH])
            pos += width + WIDTH
        else:
            pos += 1
    return result


def majority(copies):
    if not copies or any(len(item) != len(copies[0]) for item in copies):
        return None
    data = bytearray(len(copies[0]))
    for index, column in enumerate(zip(*copies)):
        for shift in range(8):
            votes = sum((value >> shift) & 1 for value in column)
            if votes * 2 == len(column):
                return None
            data[index] |= int(votes * 2 > len(column)) << shift
    return bytes(data)


def recover(data):
    copies = frames(data)
    if not 1 <= len(copies) <= 63:
        raise ValueError("Expected one capture containing 1 to 63 recognizable copies")
    intact = [item for item in copies if valid(item)]
    candidates = set(intact)
    if len(copies) >= 3:
        voted = majority(copies)
        if voted and valid(voted):
            candidates.add(voted)
    if len(candidates) != 1:
        raise ValueError("No unique CRC-valid snapshot. Leave register values unknown.")
    frame = candidates.pop()
    values = {key: int(frame[i * 8:i * 8 + 8], 16) for i, key in enumerate(KEYS)}
    present = values.pop("mac_present")
    if present not in (0, 1):
        raise ValueError("Invalid MAC flag")
    if not present and any(values.pop(k) for k in ("epinfo", "power", "devctl")):
        raise ValueError("Absent MAC has nonzero fields")
    # Reuse all IP identity, reset, role and power checks of the plain decoder.
    text = "rmx-usb-port: " + " ".join(f"{k}={v:#x}" for k, v in values.items()) + "\n"
    if not present:
        text += "rmx-usb-port: MAC skipped due to port, power or reset state\n"
    result = decode(text.encode())
    result.update(console_sha256=sha256(data).hexdigest(), recognized_copies=len(copies),
                  intact_copies=len(intact), recovered_by_vote=not intact, crc32=frame[-8:].decode())
    return result


def verify_qemu(path):
    raw = path.read_bytes()
    if len(raw) != 0x80000:
        raise ValueError("Expected two QEMU console slots")
    checks = []
    for off in (0, 0x40000):
        sig, pos, size = struct.unpack_from("<III", raw, off)
        if sig != 0x43474244 or not 0 <= pos <= size <= 0x40000 - 12:
            raise ValueError("Malformed console header")
        content = raw[off + 12:off + 12 + size]
        data = content[pos:] + content[:pos]
        clean = recover(data)
        expected = [0x20180724, 0x12345678, 0x101, 0, 0, 0, 0x501, 1, 0x200, 0,
                    0x7700, 0xabcdef01, 0xc0000000, 0, 0x2024, 0x20000000, 0x706, 0x60, 1]
        if clean["intact_copies"] != 63 or clean["registers"] != dict(zip(KEYS[1:], map(hex, expected))):
            raise ValueError("Kernel fixture differs from the expected snapshot")
        # Corrupt the prefix and multiple payload bytes of every record. Rotate
        # the stream inside one record to exercise recovery across the seam.
        damaged = bytearray(data)
        for i, match in enumerate(re.finditer(PREFIX, data)):
            start = match.start()
            damaged[start + i % len(PREFIX)] ^= 4
            for j in range(24):
                damaged[match.end() + (i * 13 + j * 5) % WIDTH] ^= 1 << ((i + j) % 8)
        cut = data.index(PREFIX) + 42
        fixed = recover(bytes(damaged[cut:] + damaged[:cut]))
        if not fixed["recovered_by_vote"] or fixed["registers"] != clean["registers"]:
            raise ValueError("Corrupted QEMU fixture did not round-trip")
        checks.append({"clean": clean, "damaged": fixed})
    return {"passed": True, "synthetic_only": True, "slots": checks}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--verify-qemu", action="store_true", help="test both synthetic QEMU slots with bit errors")
    args = parser.parse_args()
    print(json.dumps(verify_qemu(args.input) if args.verify_qemu else recover(args.input.read_bytes()), indent=2))
