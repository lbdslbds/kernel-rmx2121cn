"""Disposable UFS logical units with 4 KiB GPT blocks. No phone inputs."""
import binascii
import hashlib
from pathlib import Path
import struct
import uuid

BS = 4096
ENTRIES = 128
ENTRY = 128
TABLE_BLOCKS = ENTRIES * ENTRY // BS
CASES = ("intact", "primary-damaged", "backup-recovery", "alternate-damaged",
         "both-damaged", "third-lun-gpt")
FORCE_GPT = {"backup-recovery", "both-damaged"}
LP_CASE = "logical-super"
DENSE_CASE = "dense-super"
# Exercise a normal entry, a sparse table beyond the initial SCSI minors
# and the very last entry of both 128-entry copies.
LP_INDEX = {LP_CASE: 1, "high-super": 64, "last-super": ENTRIES, DENSE_CASE: 64}
LAYOUTS = (
    (2048, (("boot-lab", 256, 256), ("system-lab", 768, 1024))),
    (3072, (("metadata-lab", 256, 512), ("scratch-lab", 1024, 1536))),
)
BASIC = uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4").bytes_le
HEADER = struct.Struct("<8sIIIIQQQQ16sQIII")


def dense_layout():
    # Synthetic geometry with the 4 KiB MBR/GPT overhead before entry one,
    # but a header using a legacy 34-block floor. Never repair or write a GPT.
    labels = [f"opporeserve{i}" for i in range(1, 7)] + ["oppo_custom", "opporeserve10",
              "oppo_custom_alt", "md_udc", "boot", "recovery", "vbmeta", "vbmeta_system", "vbmeta_vendor"]
    labels += [f"example-{n:02d}" for n in range(len(labels) + 1, 64)]
    return tuple((label, 16 + i*3, 3) for i, label in enumerate(labels)) + (("super", 256, 4096),)


def digest(blob):
    return hashlib.sha256(blob).hexdigest()


def guid(name):
    return uuid.uuid5(uuid.NAMESPACE_URL, "https://example.invalid/ufs-lab/" + name).bytes_le


def lun_count(case):
    if case not in (*CASES, *LP_INDEX):
        raise ValueError("unknown media test")
    return 3 if case in ("third-lun-gpt", *LP_INDEX) else 2


def make_unit(lun, case, super_data=None):
    if type(lun) is not int or lun not in range(lun_count(case)):
        raise ValueError("invalid synthetic LUN or GPT case")
    if lun_count(case) == 3 and lun < 2:
        # Small raw logical units contain no partition table or executable code.
        empty = bytearray(1024 * BS)
        empty[BS:2*BS] = hashlib.shake_256(f"raw-lun-{lun}".encode()).digest(BS)
        return empty, dict(lun=lun, blocks=1024, sha256=digest(empty), partitions=[])
    blocks, parts = LAYOUTS[lun if lun < 2 else 1]
    if case in LP_INDEX:
        if super_data is None or len(super_data) != 16 * 1024 * 1024:
            raise ValueError("missing synthetic super")
        blocks, parts = 4608, (("super", 256, 4096),)
        if case == DENSE_CASE:
            parts = dense_layout()
    disk = bytearray(blocks * BS)
    # Protective MBR in logical block 0. No boot code.
    struct.pack_into("<B3sB3sII", disk, 446, 0, b"\0\2\0", 0xee, b"\xff" * 3, 1, blocks - 1)
    disk[510:512] = b"\x55\xaa"
    table = bytearray(ENTRIES * ENTRY)
    expected = []
    for i, (name, start, length) in enumerate(parts):
        number = LP_INDEX[case] if name == "super" else i + 1
        struct.pack_into("<16s16sQQQ72s", table, (number - 1) * ENTRY, BASIC, guid(name), start, start + length - 1,
                         0, name.encode("utf-16le"))
        data = super_data if name == "super" else hashlib.shake_256(b"ARM64-UFS-test-" + name.encode()).digest(length * BS)
        disk[start * BS:(start + length) * BS] = data
        expected.append(dict(name=name, number=number, first_lba=start, blocks=length, sha256=digest(data)))
    end = blocks - 1
    first, backup = (34, end - 7) if case == DENSE_CASE else (2 + TABLE_BLOCKS, end - TABLE_BLOCKS)
    disk_id = bytes(16) if case == DENSE_CASE else guid(f"disk{lun}")
    for here, other, entries in ((1, end, 2), (end, 1, backup)):
        disk[entries * BS:(entries + TABLE_BLOCKS) * BS] = table
        hdr = bytearray(HEADER.pack(b"EFI PART", 0x10000, HEADER.size, 0, 0, here, other,
                                    first, backup - 1, disk_id,
                                    entries, ENTRIES, ENTRY, binascii.crc32(table)))
        struct.pack_into("<I", hdr, 16, binascii.crc32(hdr))
        # Damage checksums, preserving data, LBA fields and signatures. LUN 1 is the control.
        if lun == 0 and (case == "both-damaged" or
                         (case in ("primary-damaged", "backup-recovery") and here == 1) or
                         (case == "alternate-damaged" and here == end)):
            hdr[16] ^= 1
        disk[here * BS:here * BS + len(hdr)] = hdr
    # ACK efi.c tries the last LBA without a valid primary only with the gpt option.
    if lun == 0 and case in ("primary-damaged", "both-damaged"):
        expected.clear()
    return disk, dict(lun=lun, blocks=blocks, sha256=digest(disk), partitions=expected)


def prepare(directory, case, super_data=None):
    """Only create regular files in a fresh temporary subdirectory."""
    directory = Path(directory)
    directory.mkdir(mode=0o700)
    units = []
    for lun in range(lun_count(case)):
        image, info = make_unit(lun, case, super_data)
        with (directory / f"lun{lun}.raw").open("xb") as stream:
            stream.write(image)
        units.append(info)
    return units


def expected_text(units):
    lines = [str(len(units))]
    for u in units:
        lines.append(f"{u['lun']} {u['blocks']} {u['sha256']} {len(u['partitions'])}")
        for p in u["partitions"]:
            lines.append(f"{p['name']} {p['number']} {p['first_lba']} {p['blocks']} {p['sha256']}")
    return ("\n".join(lines) + "\n").encode("ascii")
