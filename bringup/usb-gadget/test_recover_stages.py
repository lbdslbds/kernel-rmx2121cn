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


if __name__ == "__main__":
    unittest.main()
