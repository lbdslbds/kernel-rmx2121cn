#!/usr/bin/env python3
"""Read bounded, single-device, read-only Android LP metadata from a raw image."""
import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import struct

SECTOR = 512
PAGE = 4096
GEOMETRY = struct.Struct("<II32sIII")
HEADER = struct.Struct("<IHHI32sI32s")
DESCRIPTOR = struct.Struct("<III")
PARTITION = struct.Struct("<36sIIII")
EXTENT = struct.Struct("<QIQI")
GROUP = struct.Struct("<36sIQ")
DEVICE = struct.Struct("<QIIQ36sI")
FORMATS = (PARTITION, EXTENT, GROUP, DEVICE)
GEOM_MAGIC = 0x616c4467
HEADER_MAGIC = 0x414c5030


def require(value, reason):
    if not value:
        raise ValueError(reason)


def checksum(blob):
    return hashlib.sha256(blob).digest()


def checked_name(raw):
    key, _, pad = raw.partition(b"\0")
    require(not any(pad) and re.fullmatch(rb"[a-zA-Z0-9_.-]+", key) and key not in (b".", b".."), "invalid LP name")
    return key.decode("ascii")


def geometry(data):
    require(len(data) == PAGE, "geometry read")
    magic, size, expected, capacity, slots, block = GEOMETRY.unpack_from(data)
    require(magic == GEOM_MAGIC and size == GEOMETRY.size, "unsupported geometry")
    require(expected == checksum(data[:8] + bytes(32) + data[40:size]), "geometry checksum")
    require(block == PAGE and 1 <= slots <= 4 and PAGE <= capacity <= 1024*1024 and capacity % SECTOR == 0,
            "outside supported 4 KiB lab geometry")
    return capacity, slots, block


def parse_slot(blob, device_size, metadata_end):
    require(len(blob) >= 128, "short LP header")
    magic, major, minor, size, expected, table_len, table_hash = HEADER.unpack_from(blob)
    require(magic == HEADER_MAGIC and major == 10 and minor in (0, 1, 2), "LP version")
    require(size == (256 if minor == 2 else 128) and size + table_len <= len(blob), "LP header or table size")
    require(expected == checksum(blob[:12] + bytes(32) + blob[44:size]), "header checksum")
    if minor == 2:
        require(not any(blob[128:256]), "expanded flags or reserved bytes outside the single-device profile")
    payload = blob[size:size+table_len]
    require(table_hash == checksum(payload), "table checksum")
    tables, cursor = [], 0
    for i, layout in enumerate(FORMATS):
        off, count, stride = DESCRIPTOR.unpack_from(blob, 80 + i*12)
        require(stride == layout.size and off == cursor and 0 < count <= 8192
                and off + count * stride <= table_len, "invalid or noncanonical table descriptor")
        cursor += count * stride
        tables.append(list(layout.iter_unpack(payload[off:cursor])))
    require(cursor == table_len, "trailing table bytes")
    parts, extents, groups, devices = tables
    require(len(devices) == 1, "expected one device")
    first, alignment, offset, size_bytes, name, flags = devices[0]
    require(checked_name(name) == "super" and flags == 0 and size_bytes == device_size and size_bytes % PAGE == 0,
            "device identity or size mismatch")
    require(metadata_end <= first * SECTOR < size_bytes and first % 8 == 0, "metadata overlaps logical sectors")
    require(alignment == 0 or alignment % PAGE == 0, "alignment not compatible with 4 KiB sectors")
    require(offset == 0, "unsupported device alignment offset")
    seen, usage, names, ranges, result = set(), Counter(), set(), [], []
    require(len({checked_name(g[0]) for g in groups}) == len(groups) and all(g[1] == 0 for g in groups),
            "duplicate or slot-suffixed group")
    for label, attributes, start, count, group in parts:
        key = checked_name(label)
        require(key not in names and attributes == 1, "duplicate or non-read-only logical partition")
        names.add(key)
        require(0 <= group < len(groups) and 0 < count and start + count <= len(extents), "bad extent or group index")
        mapped, logical = [], 0
        for index in range(start, start + count):
            require(index not in seen, "reused extent")
            seen.add(index)
            length, typ, sector, source = extents[index]
            require(typ == 0 and source == 0, "only linear targets on the super device are supported")
            require(length > 0 and sector >= first and (sector + length)*SECTOR <= device_size and
                    not ((length | sector) & 7), "unaligned or out-of-range extent")
            ranges.append((sector, sector + length))
            mapped.append(dict(logical_sector=logical, physical_sector=sector, sectors=length))
            logical += length
        usage[group] += logical * SECTOR
        require(not groups[group][2] or usage[group] <= groups[group][2], "group capacity exceeded")
        result.append(dict(name=key, size=logical*SECTOR, read_only=True, extents=mapped))
    require(len(seen) == len(extents), "unreferenced extent")
    ranges.sort()
    require(all(a[1] <= b[0] for a, b in zip(ranges, ranges[1:])), "overlapping extents")
    return dict(version=f"{major}.{minor}", partitions=result, extents=len(extents),
                digest=checksum(blob[:size+table_len]).hex())


def read_raw(stream, offset, length):
    stream.seek(offset)
    data = stream.read(length)
    require(len(data) == length, "short image read")
    return data


def filesystem_signature(data):
    if data[:4] == b"\xe2\xe1\xf5\xe0":
        return "erofs"
    if data[56:58] == b"\x53\xef":
        return "ext4"
    return "unrecognized"


def crc32c(data, seed=0xffffffff):
    """Linux CRC32C convention without the final complement."""
    crc = seed
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82f63b78 if crc & 1 else 0)
    return crc


def filesystem_header(sb, size):
    """Inspect only bytes 1024..4095 of a 4 KiB-aligned mapping."""
    require(len(sb) == PAGE - 1024, "short filesystem header")
    kind = filesystem_signature(sb)
    if kind == "unrecognized":
        return {"signature": kind}
    fields = dict(block_bits=12, checksum_verified=False)
    if kind == "erofs":
        expected, compat = struct.unpack_from("<II", sb, 4)
        require(sb[12] == 12 and 128 + sb[13]*16 <= len(sb), "unsupported EROFS block or header size")
        blocks = struct.unpack_from("<I", sb, 36)[0]
        features, algs, extra = struct.unpack_from("<IHH", sb, 80)
        if features & 0x80:
            blocks |= struct.unpack_from("<H", sb, 14)[0] << 32
        if compat & 1:
            require(crc32c(sb[:4] + bytes(4) + sb[8:]) == expected, "EROFS superblock checksum")
            fields["checksum_verified"] = True
        fields.update(compat=compat, incompat=features, extra_devices=extra if features & 8 else 0,
                      compression_mask=algs if features & 2 else None)
    else:
        require(struct.unpack_from("<I", sb, 24)[0] == 2, "unsupported ext4 block size")
        blocks = struct.unpack_from("<I", sb, 4)[0]
        compat, incompat, ro = struct.unpack_from("<III", sb, 92)
        if incompat & 0x80:
            blocks |= struct.unpack_from("<I", sb, 336)[0] << 32
        if ro & 0x400:
            require(sb[373] == 1 and crc32c(sb[:1020]) == struct.unpack_from("<I", sb, 1020)[0],
                    "ext4 superblock checksum")
            fields["checksum_verified"] = True
        fields.update(compat=compat, incompat=incompat, ro_compat=ro, shared_blocks=bool(ro & 0x4000),
                      has_journal=bool(compat & 4), needs_recovery=bool(incompat & 4))
    require(0 < blocks * PAGE <= size, "filesystem outside logical partition")
    fields["blocks"] = blocks
    return {"signature": kind, kind: fields}


def inspect(stream, device_size, include_signatures=False):
    """Strict audit of both copies in every slot, without selecting an active slot."""
    a, b = (read_raw(stream, loc, PAGE) for loc in (PAGE, 2*PAGE))
    max_size, slots, block = geometry(a)
    require(geometry(b) == (max_size, slots, block), "geometry copies disagree")
    end = 3 * PAGE + 2 * max_size * slots
    require(end < device_size, "metadata area outside super")
    inventory = []
    for slot in range(slots):
        primary, backup = [parse_slot(read_raw(stream, 3*PAGE + (slot + i*slots)*max_size, max_size),
                                      device_size, end) for i in (0, 1)]
        require(primary == backup, "primary and backup metadata differ")
        if include_signatures:
            for part in primary["partitions"]:
                offset = part["extents"][0]["physical_sector"] * SECTOR
                sb = read_raw(stream, offset + 1024, PAGE - 1024)
                part.update(filesystem_header(sb, part["size"]))
        inventory.append(primary)
    return dict(block_size=block, metadata_bytes=end, copies_verified=True, slots=inventory)


def first_stage(rows, partitions):
    """Compare typed logical mounts by source name. Ignore later bind mounts."""
    choices = {}
    for line in rows:
        fields = line.split("#", 1)[0].split()
        if len(fields) < 5:
            continue
        source, target, fs, mount, fs_mgr = fields[:5]
        flags = set(fs_mgr.split(","))
        if not {"logical", "first_stage_mount"} <= flags:
            continue
        modes = set(mount.split(","))
        require("ro" in modes and "rw" not in modes, "unexpected writable logical mount")
        key = (source, fs)
        require(key not in choices, "ambiguous first-stage source and type")
        choices[key] = (target, any(f == "avb" or f.startswith("avb=") for f in flags))
    found = [choices.get((p["name"], p["signature"])) for p in partitions]
    targets = {row[0] for row in found if row}
    return dict(matches=sum(bool(x) for x in found), unique_targets=len(targets),
                missing_sources=len({key[0] for key in choices} - {p["name"] for p in partitions}),
                matching_avb_directives=sum(1 for x in found if x and x[1]),
                verified_boot_tested=False)


def audit_path(path, fstabs=()):
    require(stat.S_ISREG(path.stat().st_mode) and not path.is_symlink(), "expected raw regular file")
    with path.open("rb") as f:
        st = os.fstat(f.fileno())
        require(stat.S_ISREG(st.st_mode), "expected raw regular file")
        report = inspect(f, st.st_size, True)
    for s in report["slots"]:
        if fstabs:
            s["first_stage"] = [first_stage(f.read_text(encoding="utf-8").splitlines(), s["partitions"])
                                for f in fstabs]
        erofs = [p["erofs"] for p in s["partitions"] if "erofs" in p]
        ext4 = [p["ext4"] for p in s["partitions"] if "ext4" in p]
        s["bounded_filesystem_headers"] = len(erofs) + len(ext4)
        if erofs:
            s["erofs"] = dict(block_bits=sorted({e["block_bits"] for e in erofs}),
                              checksums_verified=sum(e["checksum_verified"] for e in erofs),
                              incompatible_feature_masks=sorted({e["incompat"] for e in erofs}),
                              extra_devices=sum(e["extra_devices"] for e in erofs),
                              legacy_layouts=sum(e["compression_mask"] is None for e in erofs),
                              compression_masks=sorted({e["compression_mask"] for e in erofs
                                                        if e["compression_mask"] is not None}))
        if ext4:
            s["ext4"] = dict(block_bits=sorted({e["block_bits"] for e in ext4}),
                             checksums_verified=sum(e["checksum_verified"] for e in ext4),
                             shared_blocks=sum(e["shared_blocks"] for e in ext4),
                             journals=sum(e["has_journal"] for e in ext4),
                             needs_recovery=sum(e["needs_recovery"] for e in ext4),
                             feature_masks=sorted({(e["compat"], e["incompat"], e["ro_compat"]) for e in ext4}))
        s["signatures"] = dict(Counter(p["signature"] for p in s["partitions"]))
        s["max_extents_per_partition"] = max(len(p["extents"]) for p in s["partitions"])
        s["partition_count"] = len(s.pop("partitions"))
        s.pop("digest")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("super_image", type=Path)
    parser.add_argument("--fstab", action="append", type=Path, default=[])
    args = parser.parse_args()
    print(json.dumps(audit_path(args.super_image, args.fstab), indent=2))
