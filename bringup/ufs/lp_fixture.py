"""Generate two disposable, fragmented read-only filesystems in a miniature super."""
import hashlib
import io
import os
from pathlib import Path
import subprocess
import uuid

from lp_layout import (GEOMETRY, GEOM_MAGIC, HEADER, HEADER_MAGIC, PARTITION, GROUP, EXTENT, DEVICE,
                       DESCRIPTOR, FORMATS, PAGE, SECTOR, checksum, inspect, require)

MIB = 1 << 20
SIZE = 16 * MIB
SLOT = 65536
SLOTS = 2
META_BYTES = 3 * PAGE + 2 * SLOT * SLOTS
# Units are MiB. The extents are deliberately not in physical order.
PARTS = (("system_lab", "erofs", 1, (13, 1, 9, 4, 8)), ("vendor_lab", "ext4", 2, (11, 2, 14, 5)))


def metadata():
    geo = GEOMETRY.pack(GEOM_MAGIC, GEOMETRY.size, bytes(32), SLOT, SLOTS, PAGE)
    geo = (geo[:8] + checksum(geo) + geo[40:]).ljust(PAGE, b"\0")
    partitions, extents = bytearray(), bytearray()
    for name, _, length, starts in PARTS:
        partitions += PARTITION.pack(name.encode(), 1, len(extents) // EXTENT.size, len(starts), 0)
        for start in starts:
            extents += EXTENT.pack(length*MIB//SECTOR, 0, start*MIB//SECTOR, 0)
    group = GROUP.pack(b"lab", 0, SIZE - MIB)
    dev = DEVICE.pack(MIB//SECTOR, MIB, 0, SIZE, b"super", 0)
    desc, tables = b"", b""
    for buf, schema in zip((partitions, extents, group, dev), FORMATS):
        desc += DESCRIPTOR.pack(len(tables), len(buf)//schema.size, schema.size)
        tables += buf
    header = HEADER.pack(HEADER_MAGIC, 10, 0, 128, bytes(32), len(tables), checksum(tables)) + desc
    header = header[:12] + checksum(header) + header[44:]
    slot = (header + tables).ljust(SLOT, b"\0")
    return bytes(PAGE) + geo * 2 + slot * (2*SLOTS)


def marker(name):
    size = 4 if name == "system_lab" else 6
    return (b"UFS ARM64 lab\n" * 8192 +
            hashlib.shake_256(b"fragmented " + name.encode()).digest(size*MIB + 65536))


def make_fs(directory, name, kind, size):
    root = directory / name
    root.mkdir(mode=0o755)
    root.chmod(0o755)
    path = root / "probe.bin"
    path.write_bytes(marker(name))
    path.chmod(0o444)
    epoch = 1700000000
    for target in (path, root):
        os.utime(target, (epoch, epoch))
    volume = directory / (name + ".raw")
    ident = str(uuid.uuid5(uuid.NAMESPACE_URL, "https://example.invalid/rmx-ufs/" + name))
    if kind == "erofs":
        subprocess.run(["mkfs.erofs", "-zlz4", "-T", str(epoch), "-U", ident, volume, root], check=True)
    elif kind == "ext4":
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext4", "-b", "4096", "-m", "0", "-N", "128",
                        "-O", "^has_journal", "-U", ident, "-E", "lazy_itable_init=0,hash_seed=" + ident,
                        "-d", root, volume, str(size // PAGE)],
                       env=dict(os.environ, E2FSPROGS_FAKE_TIME=str(epoch)), check=True)
    else:
        raise ValueError("unexpected synthetic filesystem")
    data = volume.read_bytes()
    require(size - MIB < len(data) <= size, "filesystem should span the final extent")
    return data.ljust(size, b"\0")


def make_super(tmp):
    directory = Path(tmp) / "fs"
    directory.mkdir(mode=0o700)
    block = bytearray(SIZE)
    meta = metadata()
    block[:len(meta)] = meta
    expected = [checksum(meta).hex()]
    evidence = []
    for name, kind, length, starts in PARTS:
        step = length * MIB
        image = make_fs(directory, name, kind, step * len(starts))
        for i, sector in enumerate(starts):
            block[sector*MIB:sector*MIB+step] = image[i*step:(i+1)*step]
        image_hash = checksum(image).hex()
        marker_hash = checksum(marker(name)).hex()
        expected.append(f"{name} {len(image)//PAGE} {image_hash}")
        evidence.append(dict(name=name, filesystem=kind, image_sha256=image_hash,
                             file_sha256=marker_hash, extent_count=len(starts), bytes=len(image)))
    info = inspect(io.BytesIO(block), SIZE, True)
    for slot in info["slots"]:
        for part, item in zip(slot["partitions"], evidence, strict=True):
            data = b"".join(block[e["physical_sector"]*SECTOR:(e["physical_sector"]+e["sectors"])*SECTOR]
                            for e in part["extents"])
            require(part["name"] == item["name"] and part["signature"] == item["filesystem"] and
                    checksum(data).hex() == item["image_sha256"], "LP mapping mismatch")
    return block, ("\n".join(expected) + "\n").encode("ascii"), dict(metadata_sha256=expected[0], volumes=evidence)
