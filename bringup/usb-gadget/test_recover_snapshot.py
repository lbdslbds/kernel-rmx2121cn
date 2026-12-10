import struct
import unittest
import zlib

from recover_snapshot import PREFIX, recover, verify_qemu


def frame(value=0x12345678):
    words = [1, 0x20180724, value, 0x101, 0, 0, 0, 0x501, 1, 0x200, 0,
             0x7700, 0xabcdef01, 0xc0000000, 0, 0x2024, 0x20000000, 0x706, 0x60, 1]
    data = "".join(f"{v:08x}" for v in words).encode()
    return PREFIX + data + f"{zlib.crc32(data):08x}".encode() + b" 00.\n"


class Snapshot(unittest.TestCase):
    def test_qemu_and_damaged(self):
        from pathlib import Path
        from tempfile import TemporaryDirectory
        data = frame() * 63
        slot = (struct.pack("<III", 0x43474244, len(data), len(data)) + data).ljust(0x40000, b"\0")
        with TemporaryDirectory() as directory:
            path = Path(directory) / "two.bin"
            path.write_bytes(slot * 2)
            self.assertTrue(verify_qemu(path)["passed"])

    def test_reject_bad_crc_conflicts_or_missing(self):
        bad = frame().replace(b"12345678", b"12345679")
        for data in (bad, bad * 63, frame() + frame(1), b"", frame() * 64):
            with self.assertRaises(ValueError):
                recover(data)


if __name__ == "__main__":
    unittest.main()
