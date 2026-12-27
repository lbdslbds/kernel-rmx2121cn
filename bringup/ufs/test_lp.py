import io
import struct
import unittest

from fixture import LP_CASE, BS, make_unit
from lp_fixture import META_BYTES, MIB, PARTS, PAGE, SIZE, SLOT, metadata
from lp_layout import checksum, inspect, parse_slot


class LogicalPartitions(unittest.TestCase):
    def test_geometry_and_fragment_order(self):
        meta = metadata()
        report = inspect(io.BytesIO(meta), SIZE)
        self.assertEqual(len(meta), META_BYTES)
        self.assertEqual(report["slots"][0], report["slots"][1])
        self.assertEqual(report["slots"][0]["extents"], 9)
        for (name, _, length, physical), p in zip(PARTS, report["slots"][0]["partitions"]):
            self.assertEqual(p["name"], name)
            self.assertEqual(p["size"], length * len(physical) * MIB)
            self.assertEqual([e["physical_sector"] for e in p["extents"]], [i * 2048 for i in physical])
            self.assertEqual([e["logical_sector"] for e in p["extents"]],
                             [i * length * 2048 for i in range(len(physical))])

    def test_embedded_on_lun_two(self):
        payload = metadata().ljust(SIZE, b"\0")
        block, info = make_unit(2, LP_CASE, payload)
        self.assertEqual(info["partitions"][0]["name"], "super")
        start = info["partitions"][0]["first_lba"] * BS
        self.assertEqual(block[start:start+SIZE], payload)
        self.assertEqual(make_unit(0, LP_CASE)[1]["partitions"], [])
        with self.assertRaises(ValueError):
            make_unit(2, LP_CASE)

    def test_corrupt_geometry_headers_and_tables(self):
        for off in (PAGE, 2*PAGE + 8, *(3*PAGE + i*SLOT + delta for i in range(4) for delta in (0, 12, 109, 128))):
            with self.subTest(location=off):
                bad = bytearray(metadata())
                bad[off] ^= 0x10
                with self.assertRaises(ValueError):
                    inspect(io.BytesIO(bad), SIZE)
        for truncated in (metadata()[:-1], b"", bytes(8192)):
            with self.assertRaises(ValueError):
                inspect(io.BytesIO(truncated), SIZE)
        with self.assertRaisesRegex(ValueError, "device identity"):
            inspect(io.BytesIO(metadata()), SIZE - 4096)

    def test_reject_overlaps_and_unknown_targets_even_with_valid_checksums(self):
        p = 128
        e = p + 104
        for location, fmt, value, reason in (
            (84, "I", 500000, "descriptor"), (p+36, "I", 0, "non-read-only"),
            (p+40, "I", 100, "extent or group"), (p+52+40, "I", 0, "reused extent"),
            (e+12, "Q", 1, "out-of-range"), (e, "Q", SIZE//512, "out-of-range"),
            (e+8, "I", 1, "only linear"), (e+20, "I", 1, "only linear"),
            (e+12, "Q", 2048, "overlapping"), (e+9*24+40, "Q", MIB, "group capacity"),
        ):
            with self.subTest(reason=reason):
                b = bytearray(metadata()[3*PAGE:3*PAGE+SLOT])
                struct.pack_into("<"+fmt, b, location, value)
                b[48:80] = checksum(b[128:128+432])
                b[12:44] = bytes(32)
                b[12:44] = checksum(b[:128])
                with self.assertRaisesRegex(ValueError, reason):
                    parse_slot(b, SIZE, META_BYTES)


if __name__ == "__main__":
    unittest.main()
