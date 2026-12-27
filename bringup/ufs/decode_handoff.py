#!/usr/bin/env python3
"""Decode one saved sysfs observation or matching CRC-valid console records."""
import argparse
import binascii
from collections import defaultdict
import json
from pathlib import Path
import re

LIVE = re.compile(rb"RMXUFS1:([0-9a-f]{32}):([0-9a-f]{8})")
LOG = re.compile(LIVE.pattern + rb":([0-9]{2})( {0,16})\.")
STATES = ("not_run", "tree_mismatch", "prerequisites_missing", "clock_error",
          "monitor_error", "unstable", "sampled")
GATES = {11: "unipro_sysclk", 12: "unipro_tick", 13: "mp_sap_bclk", 28: "ufs",
         29: "aes_ufsfde", 30: "ufs_tick", 5: "ufs_axi"}
PARENTS = ("clk26m", "mainpll_d4_d4", "mainpll_d4_d8", "univpll_d4_d4",
           "mainpll_d6_d2", "mainpll_d5_d2", "msdcpll_d2")
RAILS = ("vemc", "vufs", "va12", "va09")


def extract(raw, pstore=False):
    if not pstore:
        match = LIVE.fullmatch(raw.rstrip(b"\r\n"))
        if not match or binascii.crc32(match[1]) != int(match[2], 16):
            raise ValueError("invalid sysfs record or checksum")
        return match[1], 1
    groups = defaultdict(set)
    for m in LOG.finditer(raw):
        index = int(m[3])
        if index < 31 and len(m[4]) == index % 17 and binascii.crc32(m[1]) == int(m[2], 16):
            groups[m[1]].add(index)
    if len(groups) != 1:
        raise ValueError("no valid record or multiple conflicting snapshots")
    words, copies = next(iter(groups.items()))
    if len(copies) < 2:
        raise ValueError("need two distinct CRC-checked console copies")
    return words, len(copies)


def decode(raw, pstore=False):
    data, copies = extract(raw, pstore)
    state, gated, mux, rails = (int(data[i:i+8], 16) for i in range(0, 32, 8))
    if state >= len(STATES) or (state != 6 and any((gated, mux, rails))):
        raise ValueError("unknown state or partial observation")
    report = dict(state=STATES[state], crc_valid=True, copies=copies, source="pstore" if pstore else "sysfs",
                  ufs_host_probed=False, link_verified=False, storage_access_authorized=False)
    if state == 6:
        if gated & ~sum(1 << bit for bit in GATES) or mux & ~0x87 or mux & 7 == 7 or rails & ~15:
            raise ValueError("reserved bits or invalid source")
        report.update(infra_gated={name: bool(gated & (1 << bit)) for bit, name in GATES.items()},
                      ufs_parent_selector=mux & 7, ufs_parent=PARENTS[mux & 7],
                      cfg12_bit23=bool(mux & 0x80),
                      rail_monitor_on={name: bool(rails & (1 << i)) for i, name in enumerate(RAILS)})
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("record", type=Path)
    parser.add_argument("--pstore", action="store_true")
    args = parser.parse_args()
    print(json.dumps(decode(args.record.read_bytes(), args.pstore), indent=2))


if __name__ == "__main__":
    main()
