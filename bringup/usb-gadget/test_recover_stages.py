import unittest
import zlib

from recover_stages import PREFIX, recover_stages


def batch(name, value):
    body = f"{name:<16}:{value:08x}".encode()
    record = PREFIX + body + f":{zlib.crc32(body):08x}".encode()
    rows = []
    for i in range(31):
        buf = bytearray(record)
        buf[i % len(PREFIX)] ^= 8
        for j in range(6):
            buf[len(PREFIX) + (i * 13 + j * 3) % 34] ^= 1 << ((i + j) % 8)
        rows.append(bytes(buf) + b"\n")
    return b"".join(rows)


class Stages(unittest.TestCase):
    def test_rotated_corrupt_batches(self):
        log = batch("init", 1) + batch("configured", 512) + batch("authorized", 1)
        result = recover_stages(log[303:] + log[:303])
        self.assertEqual({(s["name"], s["value"], s["intact"]) for s in result["stages"]},
                         {("init", 1, 0), ("configured", 512, 0), ("authorized", 1, 0)})

    def test_bad_crc(self):
        self.assertEqual(recover_stages((PREFIX + b"init            :00000001:00000000\n") * 31)["stages"], [])

    def test_kernel_readback_with_zero_and_unsigned_values(self):
        # Keep a measured zero distinct from an absent counter. The console
        # may wrap between kernel sampling and a later FunctionFS event.
        pairs = [("mac-active", 1), ("irq-count", 0), ("irq-levels", 0x81000000),
                 ("connect-power", 0x60e1), ("udc-bound", 1)]
        log = b"".join(batch(k, v) for k, v in pairs)
        r = recover_stages(log[71:] + log[:71])
        self.assertFalse(r["chronological_order_known"])
        self.assertEqual({(s["name"], s["value"]) for s in r["stages"]}, set(pairs))

    def test_distinct_values_are_not_silently_collapsed(self):
        r = recover_stages(batch("irq-count", 10) + batch("irq-count", 11))
        self.assertEqual([s["value"] for s in r["stages"]], [10, 11])


if __name__ == "__main__":
    unittest.main()
