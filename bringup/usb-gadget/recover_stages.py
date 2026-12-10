#!/usr/bin/env python3
"""Recover CRC-checked PID 1 and MTU3 records from one possibly rotated console."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import zlib

from recover_snapshot import majority

PREFIX = b"RMXDEV1:"
WIDTH = 34  # 16 name bytes, colon, 8 hex digits, colon, 8 CRC digits


def checked(row):
    return (row is not None and re.fullmatch(rb"[a-z0-9-]{1,16} *:[0-9a-f]{8}:[0-9a-f]{8}", row)
            and row[16:17] == b":" and zlib.crc32(row[:25]) == int(row[26:], 16))


def recover_stages(data):
    ring = data + data[:len(PREFIX) + WIDTH - 1]
    prefix = int.from_bytes(PREFIX, "big")
    rows = []
    for i in range(len(data)):
        j = i + len(PREFIX)
        if (int.from_bytes(ring[i:j], "big") ^ prefix).bit_count() <= 9:
            row = ring[j:j + WIDTH]
            if len(row) == WIDTH:
                rows.append(row)
    if len(rows) > 4096:
        raise ValueError("Too many possible records for a single console")
    found = {r for r in rows if checked(r)}
    # Overlapping windows let a batch cross the file boundary. CRC filters
    # mixed batches. Report only values supported by matching nearby rows.
    for width in (31, 15, 7, 3):
        if width > len(rows):
            continue
        for i in range(len(rows)):
            group = (rows + rows[:width])[i:i + width]
            voted = majority(group)
            if checked(voted):
                target = int.from_bytes(voted, "big")
                if sum((int.from_bytes(r, "big") ^ target).bit_count() <= 32 for r in group) > width // 2:
                    found.add(voted)
    return dict(console_sha256=hashlib.sha256(data).hexdigest(), recognizable=len(rows),
                chronological_order_known=False,
                stages=[dict(name=r[:16].decode().strip(), value=int(r[17:25], 16),
                             crc32=r[26:].decode(), intact=rows.count(r)) for r in sorted(found)])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("console", type=Path)
    print(json.dumps(recover_stages(parser.parse_args().console.read_bytes()), indent=2))
