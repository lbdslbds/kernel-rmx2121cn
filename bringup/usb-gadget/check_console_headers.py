#!/usr/bin/env python3
"""Exercise the OEM reader's bounds checks on actual QEMU console bytes."""
import argparse
import hashlib
import json
from pathlib import Path
import struct

from recover_snapshot import recover


SLOT = 0x40000
CAPACITY = 0x3C000
HEADER = struct.Struct("<III")
MAGIC = 0x43474244
BLANK = b" " * 255 + b"\n"


def exported(body, magic, start, size):
    if magic != MAGIC or not 0 <= start <= size <= len(body) or size == 0:
        return None
    return body[start:size] + body[:start]


def check_slot(raw):
    magic, start, size = HEADER.unpack_from(raw)
    body = raw[HEADER.size:]
    if len(raw) != SLOT or magic != MAGIC or size != CAPACITY or not 0 < start < 0x1C000:
        raise ValueError("Unexpected header or guest log too long for the tested margin")
    # The two passes both begin at offset zero. Check every byte outside the
    # guest log, including the physical tail beyond the logical ring.
    blank = (BLANK * (SLOT // len(BLANK)))[:len(body)]
    if body[start:] != blank[start:] or b"RMX618_PAD: initialized" not in body[:start]:
        raise ValueError("Missing initialization marker or stale bytes in the slot")
    expected = recover(exported(body, magic, start, size))
    if expected["intact_copies"] != 63:
        raise ValueError("Incomplete reference sample")
    tested = 0
    for field in (1, 2):
        for bit in range(18):
            header = [magic, start, size]
            header[field] ^= 1 << bit
            data = exported(body, *header)
            if data is None:
                raise ValueError(f"OEM reader rejected field {field}, bit {bit}")
            sample = recover(data)
            if sample["registers"] != expected["registers"] or sample["intact_copies"] != 63:
                raise ValueError("Rotated or truncated output lost the sample")
            tested += 1
    # Negative controls. A bad signature or an out-of-range header still
    # prevents export. An ordinary short ring can fail for a one-byte error.
    for bad in ((magic ^ 1, start, size), (magic, start, size ^ (1 << 18)),
                (magic, start + 1, start)):
        if exported(body, *bad) is not None:
            raise ValueError("Accepted an invalid header")
    return dict(start=start, size=size, single_bit_cases_passed=tested,
                invalid_controls_rejected=3, unused_bytes_initialized=True)


def check(path):
    raw = path.read_bytes()
    if len(raw) != 2 * SLOT:
        raise ValueError("Expected exactly two physical slots")
    slots = [check_slot(raw[i:i + SLOT]) for i in (0, SLOT)]
    return dict(passed=True, synthetic_only=True, physical_reset_retention_tested=False,
                snapshot_sha256=hashlib.sha256(raw).hexdigest(), slots=slots)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path)
    print(json.dumps(check(parser.parse_args().snapshot), indent=2))
