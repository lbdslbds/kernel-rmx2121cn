"""Check the emulated UFS command path independently of the guest."""
from collections import Counter
import re

READS = {0x08, 0x28, 0x88, 0xa8}
# TUR, REQUEST SENSE, INQUIRY, MODE SENSE(6/10), READ CAPACITY(10),
# LOG SENSE, SERVICE ACTION IN(16) and REPORT LUNS.
SCSI = READS | {0x00, 0x03, 0x12, 0x1a, 0x25, 0x4d, 0x5a, 0x9e, 0xa0}
# QUERY is a separate management protocol. The UFS driver sets fDeviceInit.
QUERY = {1: "read_descriptor", 3: "read_attribute", 5: "read_flag", 6: "set_flag"}
COMMAND = re.compile(r"ufs_exec_scsi_cmd slot \d+, lun 0x([0-9a-f]+), opcode 0x([0-9a-f]+)$")
MANAGEMENT = re.compile(r"ufs_exec_query_cmd slot \d+, opcode 0x([0-9a-f]+)$")


def verify_guard(console, emitted_sets):
    denied = Counter()
    init_count = 0
    for line in console.splitlines():
        if "RMX_UFS_GUARD " not in line:
            continue
        label = line.split("RMX_UFS_GUARD ", 1)[1]
        match = re.fullmatch(r"query-denied op=04 idn=([0-9a-f]{2})", label)
        if match:
            denied[match.group(1)] += 1
        elif label == "init-flag idn=01":
            init_count += 1
        else:
            raise ValueError(f"unrecognized UFS guard event: {label[:80]}")
    if not denied or not init_count or init_count != emitted_sets:
        raise ValueError("missing WRITE_ATTR denial or fDeviceInit trace mismatch")
    return dict(blocked_write_attributes=dict(denied), fdeviceinit_commands=init_count)


def verify_trace(text, units=2):
    commands = Counter()
    management = Counter()
    reads = Counter()
    for line in text.splitlines():
        if "ufs_exec_scsi_cmd" in line:
            match = COMMAND.search(line)
            if not match:
                raise ValueError(f"unrecognized SCSI trace: {line[:150]}")
            lun, op = (int(x, 16) for x in match.groups())
            if op not in SCSI:
                raise ValueError(f"unexpected SCSI opcode 0x{op:02x} on LUN {lun:#x}")
            if op in READS:
                reads[lun] += 1
            commands[f"{lun:02x}:{op:02x}"] += 1
        if "ufs_exec_query_cmd" in line:
            match = MANAGEMENT.search(line)
            if not match or int(match.group(1), 16) not in QUERY:
                raise ValueError(f"unexpected UFS query: {line[:150]}")
            management[QUERY[int(match.group(1), 16)]] += 1
    if units not in (2, 3) or set(reads) != set(range(units)) or not management["read_descriptor"] or not management["set_flag"]:
        raise ValueError("missing LUN reads or controller initialization")
    return dict(scsi_lun_opcode=dict(sorted(commands.items())), queries=dict(sorted(management.items())),
                read_commands={str(k): v for k, v in sorted(reads.items())}, media_write_commands=0)
