import binascii
from pathlib import Path
import re
import unittest

from decode_host import decode


def record(state=8, power=7, values=None):
    if values is None:
        values = [0x1800003, 0x200, 9, 1, 3, 2, 1, 1, 0] if state == 8 else [0] * 9
    data = "".join(f"{i:08x}" for i in (state, power, *values)).encode()
    return b"RMXHCI1:" + data + f":{binascii.crc32(data):08x}".encode()


class HostStatus(unittest.TestCase):
    def test_status(self):
        parsed = decode(record() + b"\r\n")
        self.assertTrue(parsed["host_snapshot_complete"] and parsed["device_present"] and parsed["uic_ready"])
        self.assertTrue(parsed["refclk_request"] and parsed["refclk_ack"])
        self.assertFalse(parsed["link_verified"] or parsed["dma_tested"] or parsed["media_commands_issued"])
        self.assertEqual(parsed["ufshci_version"], "2.0")
        self.assertEqual(parsed["single_doorbell_transfer_slots"], 4)
        self.assertEqual(parsed["transfer_doorbell_bits"], 1)
        self.assertEqual(parsed["task_doorbell_bits"], 1)
        self.assertTrue(parsed["advertises_64bit_addressing"])
        self.assertFalse(parsed["transfer_list_ready"] or parsed["task_list_running"])

    def test_incomplete_and_conflicts(self):
        for state in (*range(8), 9, 10):
            data = decode(record(state, 0 if state < 4 or state > 8 else 6 if state == 4 else 7))
            self.assertFalse(data["host_snapshot_complete"])
            self.assertEqual(data["host_register_reads_started"], state >= 6)
            self.assertNotIn("host_enabled", data)
        for bad in [record(0, 7), record(4, 7), record(4, 16), record(5, 6), record(8, 3),
                    record(9, 7), record(10, 7), record(11, 0), record(7, 7, [1]*9), record(8, 7, [0]*9),
                    record() + record(), record()[:-1], record()[1:]]:
            with self.assertRaises(ValueError):
                decode(bad)
        for i in range(9):
            vals = [1] * 9
            vals[i] = 0xffffffff
            with self.assertRaises(ValueError):
                decode(record(values=vals))

    def test_every_bit(self):
        raw = record()
        for i in range(len(raw)):
            for bit in range(8):
                with self.assertRaises(ValueError):
                    decode(raw[:i] + bytes([raw[i] ^ (1 << bit)]) + raw[i+1:])

    def test_pstore(self):
        a = record() + b":00.\n"
        b = record() + b":18 .\n"
        self.assertEqual(decode(a + b + a, True)["copies"], 2)
        for bad in [a + a, b, a + b + record(5) + b":02  .\n", a + record() + b":31."]:
            with self.assertRaises(ValueError):
                decode(bad, True)

    def test_mmio_boundary(self):
        folder = Path(__file__).parent
        host = (folder/"host-readout.h").read_text()
        self.assertEqual([int(v, 16) for v in re.findall(r"case (0x[0-9a-f]+):", host)],
                         [0,8,0x30,0x34,0x144,0x58,0x78,0x60,0x80])
        self.assertEqual(host.count("readl("), 3)
        self.assertEqual(host.count("ioremap("), 2)
        self.assertNotRegex(host + (folder/"host-policy.h").read_text(),
                            r"\b(?:\w*write[lwbq]\w*|regmap_write|memcpy_toio|arm_smccc_smc|dma_map_\w+)\s*\(")
        self.assertNotIn("0x11fa0000", host)


if __name__ == "__main__":
    unittest.main()
