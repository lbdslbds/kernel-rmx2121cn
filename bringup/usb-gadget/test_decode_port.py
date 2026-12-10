import unittest

from decode_port import decode


BASE = b"""[0.07] rmx-usb-port: id=0x20180724 sub=0 cap=0x1 reset=0 dev=0 dev_rst=0
[0.07] rmx-usb-port: sts1=0x501 sts2=0x1 otg=0x200 u2=0
[0.07] rmx-usb-port: acr1=0x7700 acr5=0 acr6=0xc0000000 dtm0=0 dtm1=0x2024 phya1=0x20000000
"""
MAC = b"rmx-usb-port: epinfo=0x706 power=0x60 devctl=0x1\n"
SKIP = b"rmx-usb-port: MAC skipped due to port, power or reset state\n"


class Snapshot(unittest.TestCase):
    def test_active(self):
        result = decode(BASE + MAC)
        self.assertTrue(result["port"]["otg_vbus_valid_bit"])
        self.assertEqual(result["phy"]["rev6"], 3)
        self.assertTrue(result["phy"]["force_vbus_valid"])
        self.assertEqual(result["mac"]["tx_endpoints"], 6)
        self.assertEqual(result["mac"]["rx_endpoints"], 7)
        self.assertFalse(result["usb_enumeration_tested"])

    def test_inactive(self):
        for old, new in [(b"u2=0", b"u2=0x4"), (b"dev=0", b"dev=0x1"),
                         (b"sts1=0x501", b"sts1=0x500"), (b"sts2=0x1", b"sts2=0")]:
            blocked = BASE.replace(old, new)
            self.assertIsNone(decode(blocked + SKIP)["mac"])
            with self.assertRaises(ValueError):
                decode(blocked + MAC)

    def test_reject_incomplete_or_mixed(self):
        for data in (b"", BASE, BASE + SKIP, BASE + MAC + MAC, BASE + MAC + SKIP,
                     BASE.replace(b"20180724", b"ffffffff") + MAC):
            with self.assertRaises(ValueError):
                decode(data)


if __name__ == "__main__":
    unittest.main()
