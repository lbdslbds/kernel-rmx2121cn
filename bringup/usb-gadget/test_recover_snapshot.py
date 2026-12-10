import struct
import unittest
import zlib

from recover_snapshot import PREFIX, recover, verify_qemu


def frame(value=0x12345678, *, skipped=False, stray_mac=False):
    words = [1, 0x20180724, value, 0x101, 0, 0, 0, 0x501, 1, 0x200, 0,
             0x7700, 0xabcdef01, 0xc0000000, 0, 0x2024, 0x20000000, 0x706, 0x60, 1]
    if skipped:
        words[0] = 0
        words[10] = 4  # Host selected, so the kernel skips the MAC reads.
        words[-3:] = [0, 0, int(stray_mac)]
    data = "".join(f"{v:08x}" for v in words).encode()
    return PREFIX + data + f"{zlib.crc32(data):08x}".encode() + b" 00.\n"


class Snapshot(unittest.TestCase):
    def test_skipped_mac_across_ring_boundary(self):
        data = frame(skipped=True)
        result = recover(data[45:] + data[:45])
        self.assertTrue(result["port"]["usb2_host_selected"])
        self.assertFalse(result["mac_read_gate_passed"])
        self.assertIsNone(result["mac"])
        self.assertNotIn("epinfo", result["registers"])
        with self.assertRaises(ValueError):
            recover(frame(skipped=True, stray_mac=True))

    def test_valid_copy_conflicts_with_majority(self):
        # Three damaged copies vote for a different CRC-valid capture.
        copies = []
        for i in range(3):
            damaged = bytearray(frame(1))
            damaged[len(PREFIX) + i] ^= 1
            copies.append(bytes(damaged))
        self.assertTrue(recover(b"".join(copies))["recovered_by_vote"])
        with self.assertRaises(ValueError):
            recover(frame(0) + b"".join(copies + copies))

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
