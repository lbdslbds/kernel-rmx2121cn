import json
from pathlib import Path
import struct
import unittest
import zlib

from recover_snapshot import KEYS, PREFIX, recover, verify_qemu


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
    def test_phone_summary_with_synthetic_damage(self):
        # Rebuild only the payload from the published values. The original
        # console and its actual bit errors stay on the device owner's host.
        path = Path(__file__).resolve().parents[2] / "reports/device-usb-pad-20261210.json"
        expected = json.loads(path.read_bytes())["phone"]["snapshot"]
        values = [int(expected["mac_read_gate_passed"])]
        values.extend(int(expected["registers"][key], 16) for key in KEYS[1:])
        payload = "".join(f"{v:08x}" for v in values).encode()
        self.assertEqual(f"{zlib.crc32(payload):08x}", expected["crc32"])
        copies = []
        for i in range(63):
            row = bytearray(payload + expected["crc32"].encode())
            for j in range(32):
                row[(17 * i + 3 * j) % len(row)] ^= 1 << ((i + j) % 8)
            copies.append(PREFIX + bytes(row) + b"\n")
        data = b"".join(copies)
        result = recover(data[53:] + data[:53])
        for key in ("registers", "port", "phy", "mac", "crc32", "intact_copies",
                    "recognized_copies", "recovered_by_vote", "usb_enumeration_tested"):
            self.assertEqual(result[key], expected[key])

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
