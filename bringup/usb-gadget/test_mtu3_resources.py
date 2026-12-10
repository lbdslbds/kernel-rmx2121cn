import struct
import unittest

from check_mtu3_resources import check


class Resources(unittest.TestCase):
    def setUp(self):
        cells = struct.pack(">I", 2)
        self.usb = dict(reg=struct.pack(">4Q", 0x11201000, 0x3000, 0x11203e00, 0x100),
                        phys=struct.pack(">II", 42, 0), interrupts=struct.pack(">III", 0, 96, 4))
        self.usb.update({"reg-names": b"mac\0ippc\0", "interrupt-names": b"ssusb_mac\0"})
        self.phy = dict(reg=struct.pack(">4Q", 0x11e40000, 0x10000, 0x11203e00, 0x100),
                        phandle=struct.pack(">I", 42))
        self.phy["reg-names"] = b"sif_base\0ippc\0"
        self.nodes = {"/": {"#address-cells": cells, "#size-cells": cells},
                      "/mtu3_0@11200000": self.usb, "/usb0phy@11e40000": self.phy}

    def test_candidate(self):
        report = check(self.nodes)
        self.assertEqual(report["oem_mac_ippc_overlap_bytes"], 256)
        self.assertEqual(report["candidate_mac"], ["0x11201000", "0x2e00"])
        self.assertEqual(report["unassigned_tail_bytes"], 256)
        self.assertFalse(report["complete_driver_access_checked"])

    def test_wrong_port(self):
        self.usb["phys"] = struct.pack(">II", 42, 1)
        with self.assertRaises(ValueError):
            check(self.nodes)

    def test_duplicate_range_names(self):
        self.phy["reg-names"] = b"ippc\0ippc\0"
        with self.assertRaises(ValueError):
            check(self.nodes)

    def test_changed_ippc(self):
        self.phy["reg"] = struct.pack(">4Q", 0x11e40000, 0x10000, 0x11203f00, 0x100)
        with self.assertRaises(ValueError):
            check(self.nodes)


if __name__ == "__main__":
    unittest.main()
