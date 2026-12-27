#!/usr/bin/env python3
"""Decode a saved RMXHCI1 line or independent, CRC-valid console copies."""
import argparse
import binascii
from collections import defaultdict
import json
from pathlib import Path
import re

LIVE = re.compile(rb"RMXHCI1:([a-f0-9]{88}):([a-f0-9]{8})")
LOG = re.compile(LIVE.pattern + rb":(\d{2})( {0,16})\.")
STATES = ("not_run", "prerequisites_missing", "power_read_error", "power_changed",
          "power_condition_unmet", "mapping_failed", "invalid_read", "unstable", "sampled",
          "post_power_read_error", "post_power_changed")
VERSIONS = {0x10000: "1.0", 0x10100: "1.1", 0x200: "2.0", 0x210: "2.1",
            0x300: "3.0", 0x310: "3.1", 0x400: "4.0", 0x410: "4.1"}


def extract(raw, pstore=False):
    if not pstore:
        m = LIVE.fullmatch(raw.rstrip(b"\r\n"))
        if not m or binascii.crc32(m[1]) != int(m[2], 16):
            raise ValueError("invalid HCI line or CRC32")
        return m[1], 1
    groups = defaultdict(set)
    for m in LOG.finditer(raw):
        number = int(m[3])
        if number < 31 and len(m[4]) == number % 17 and binascii.crc32(m[1]) == int(m[2], 16):
            groups[m[1]].add(number)
    if len(groups) != 1:
        raise ValueError("no intact record or conflicting snapshots")
    data, indexes = next(iter(groups.items()))
    if len(indexes) < 2:
        raise ValueError("two distinct CRC-valid console copies required")
    return data, len(indexes)


def decode(raw, pstore=False):
    data, copies = extract(raw, pstore)
    state, power, *values = (int(data[i:i+8], 16) for i in range(0, 88, 8))
    if (state >= len(STATES) or power & ~15 or (state < 4 and power) or
            (state == 4 and power == 7) or (5 <= state <= 8 and power != 7) or (state > 8 and power) or
            (state != 8 and any(values))):
        raise ValueError("inconsistent host observation")
    result = dict(source="pstore" if pstore else "sysfs", crc_valid=True, copies=copies,
                  state=STATES[state], host_snapshot_complete=state == 8, host_register_reads_started=state >= 6,
                  link_verified=False, dma_tested=False, media_commands_issued=False)
    if 4 <= state <= 8:
        result["indicators"] = dict(ext_pmic_en1=bool(power & 1), msdcpll_enabled=bool(power & 2),
                                    msdcpll_power_on=bool(power & 4), msdcpll_isolated=bool(power & 8))
    if state != 8:
        return result
    cap, ver, hcs, hce, ref, transfers, tasks, tr_run, tm_run = values
    if not cap or not ver or 0xffffffff in values:
        raise ValueError("invalid MMIO value")
    result.update(
        version_raw=f"0x{ver:08x}", ufshci_version=VERSIONS.get(ver, "unrecognized"),
        capabilities=f"0x{cap:08x}", single_doorbell_transfer_slots=(cap & 31) + 1,
        task_management_slots=((cap >> 16) & 7) + 1, advertises_64bit_addressing=bool(cap & (1 << 24)),
        auto_hibern8_capable=bool(cap & (1 << 23)),
        status_raw=f"0x{hcs:08x}", host_enabled=bool(hce & 1), device_present=bool(hcs & 1),
        transfer_list_ready=bool(hcs & 2), task_list_ready=bool(hcs & 4), uic_ready=bool(hcs & 8),
        host_error=bool(hcs & 16), device_error=bool(hcs & 32),
        refclk_request=bool(ref & 1), refclk_ack=bool(ref & 2),
        transfer_list_running=bool(tr_run & 1), task_list_running=bool(tm_run & 1),
        transfer_doorbell_bits=transfers.bit_count(), task_doorbell_bits=tasks.bit_count())
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("record", type=Path)
    parser.add_argument("--pstore", action="store_true")
    args = parser.parse_args()
    print(json.dumps(decode(args.record.read_bytes(), args.pstore), indent=2))
