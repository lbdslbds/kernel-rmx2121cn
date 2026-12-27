import binascii
import unittest

from check_handoff import expected_for, synthetic, HOST, PHY, TOP, VCC, APMIXED, cells
from decode_handoff import decode


def record(state=6, gates=0x10000820, mux=0x85, rails=9):
    data = f"{state:08x}{gates:08x}{mux:08x}{rails:08x}".encode()
    return b"RMXUFS1:" + data + f":{binascii.crc32(data):08x}".encode()


class Handoff(unittest.TestCase):
    def test_pll_resource(self):
        tree = synthetic(hci=True)
        self.assertEqual(expected_for(tree, hci=True), tree)
        self.assertEqual(expected_for(tree), synthetic())
        with self.assertRaises(ValueError):
            expected_for(synthetic(), hci=True)
        for key, value in (("status", b"disabled\0"), ("reg", cells(0, 0x1000c000, 0, 0x1000)),
                           ("compatible", b"syscon\0")):
            bad = synthetic(hci=True)
            bad[APMIXED][key] = value
            with self.assertRaises(ValueError):
                expected_for(bad, hci=True)

    def test_record(self):
        data = decode(record() + b"\r\n")
        self.assertEqual(data["ufs_parent"], "mainpll_d5_d2")
        self.assertTrue(data["cfg12_bit23"])
        self.assertEqual(sorted(k for k, v in data["infra_gated"].items() if v), ["ufs", "ufs_axi", "unipro_sysclk"])
        self.assertEqual(data["rail_monitor_on"], {"vemc": True, "vufs": False, "va12": False, "va09": True})
        self.assertFalse(data["link_verified"] or data["storage_access_authorized"])
        for state in range(6):
            d = decode(record(state, 0, 0, 0))
            self.assertNotIn("infra_gated", d)

    def test_reject_malformed(self):
        for bad in (record()[:-1], record().replace(b"00000006", b"00000005"), record(5), record(7),
                    record(gates=1), record(mux=7), record(mux=8), record(rails=16), record() + record()):
            with self.assertRaises(ValueError):
                decode(bad)

    def test_pstore(self):
        a = b"printk " + record() + b":00.\n"
        b = b"printk " + record() + b":01 .\n"
        self.assertEqual(decode(a+b+a, True)["copies"], 2)
        for bad in (a+a, b, a+b+record(rails=1)+b":02  .\n", a+b.replace(b":01 .", b":31 .")):
            with self.assertRaises(ValueError):
                decode(bad, True)

    def test_clock_provider_references(self):
        self.assertEqual(expected_for(synthetic(127, 128, 129)), synthetic(127, 128, 129))
        for path, key, data in ((HOST, "vcc-supply", cells(101)), (TOP, "phandle", cells(71)),
                                (VCC, "regulator-name", b"vufs\0"), (PHY, "status", b"disabled\0"),
                                (HOST, "iommus", cells(1, 2)), (HOST, "interrupts", cells(0, 94, 4))):
            changed = synthetic()
            changed[path][key] = data
            with self.assertRaises(ValueError):
                expected_for(changed)


if __name__ == "__main__":
    unittest.main()
