import binascii
import struct
import tempfile
import unittest
from pathlib import Path

from fixture import BS, CASES, LAYOUTS, digest, lun_count, make_unit, prepare
from qemu_lab import guest_check, OK, RELEASE, trace_evidence
from replay_report import recount
from trace_check import verify_trace, verify_guard


class SyntheticMedia(unittest.TestCase):
    def test_layout_and_recovery(self):
        for case in CASES:
            for lun in range(lun_count(case)):
                with self.subTest(case=case, lun=lun):
                    blob, info = make_unit(lun, case)
                    count = len(blob) // 4096
                    if case == "third-lun-gpt" and lun < 2:
                        self.assertEqual((count, blob[:BS], info["partitions"]), (1024, bytes(BS), []))
                        self.assertNotIn(b"EFI PART", blob)
                        continue
                    layout = LAYOUTS[min(lun, 1)]
                    self.assertEqual((blob[450], blob[510:512]), (0xee, b"\x55\xaa"))
                    self.assertEqual(struct.unpack_from("<II", blob, 454), (1, count - 1))
                    self.assertEqual(info["sha256"], digest(blob))
                    self.assertEqual(count, layout[0])
                    ok = []
                    for current, other, entry in ((1, count - 1, 2), (count - 1, 1, count - 5)):
                        hdr = blob[current * BS:current * BS + 92]
                        self.assertEqual(hdr[:8], b"EFI PART")
                        crc = struct.unpack_from("<I", hdr, 16)[0]
                        hdr[16:20] = bytes(4)
                        ok.append(binascii.crc32(hdr) == crc)
                        self.assertEqual(struct.unpack_from("<QQQQ", hdr, 24), (current, other, 6, count - 6))
                        self.assertEqual(struct.unpack_from("<QII", hdr, 72), (entry, 128, 128))
                        table = blob[entry * BS:(entry + 4) * BS]
                        self.assertEqual(struct.unpack_from("<I", hdr, 88)[0], binascii.crc32(table))
                        self.assertEqual(table, blob[2 * BS:6 * BS])
                        last = 5
                        for i, part in enumerate(info["partitions"]):
                            offset = 128 * i
                            start, end = struct.unpack_from("<QQ", table, offset + 32)
                            label = table[offset+56:offset+128].decode("utf-16le").rstrip("\0")
                            self.assertEqual((label, start, end+1-start), layout[1][i])
                            self.assertGreater(start, last)
                            self.assertLessEqual(end, count - 6)
                            last = end
                            self.assertEqual(part["sha256"], digest(blob[start * BS:(end+1) * BS]))
                    self.assertEqual(ok, [lun != 0 or case in ("intact", "alternate-damaged"),
                                          lun != 0 or case not in ("both-damaged", "alternate-damaged")])
                    found = ok[0] or (case == "backup-recovery" and ok[1])
                    self.assertEqual(len(info["partitions"]), 2 if found else 0)

    def test_only_recovery_option_changes(self):
        default, hidden = make_unit(0, "primary-damaged")
        forced, recovered = make_unit(0, "backup-recovery")
        self.assertEqual(default, forced)
        self.assertEqual(hidden["partitions"], [])
        self.assertEqual(recovered["partitions"], make_unit(0, "intact")[1]["partitions"])

    def test_no_arbitrary_images(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(FileExistsError):
                prepare(Path(tmp), "intact")
        for pair in ((2, "intact"), (-1, "intact"), (0, "unknown")):
            with self.assertRaises(ValueError):
                make_unit(*pair)


TRACE = """ufs_exec_query_cmd slot 0, opcode 0x6
ufs_exec_query_cmd slot 0, opcode 0x1
ufs_exec_scsi_cmd slot 1, lun 0x0, opcode 0x28
ufs_exec_scsi_cmd slot 2, lun 0x1, opcode 0x88
"""


class Evidence(unittest.TestCase):
    def test_recount_rejects_changed_summaries_or_evidence(self):
        console = "RMX_UFS_GUARD init-flag idn=01\nRMX_UFS_GUARD query-denied op=04 idn=03"
        trace = verify_trace(TRACE)
        trace["kernel_guard"] = verify_guard(console, 1)
        proof = trace_evidence(TRACE, console)
        item = dict(case="intact", evidence=proof, trace=trace)
        self.assertEqual(recount(item), trace)
        trace["read_commands"]["0"] += 1
        with self.assertRaisesRegex(ValueError, "disagree"):
            recount(item)
        trace["read_commands"]["0"] -= 1
        for extra in ("bad", "ufs_exec_scsi_cmd slot 1, lun 0x0, opcode 0x2a",
                      "ufs_exec_query_cmd slot 1, opcode 0x4", proof["controller"][2]):
            with self.assertRaises(ValueError):
                recount(dict(item, evidence=dict(proof,controller=proof["controller"] + [extra])))
        with self.assertRaises(ValueError):
            recount(dict(item, evidence=dict(proof,guard=proof["guard"][1:])))

    def test_replay_evidence_strips_noise_and_retains_every_command(self):
        console = ("unrelated output\n[5] RMX_UFS_GUARD init-flag idn=01\n"
                   "[5] RMX_UFS_GUARD query-denied op=04 idn=0d\n")
        proof = trace_evidence("header\n" + TRACE.replace("ufs_exec", "123: ufs_exec"), console)
        self.assertEqual(proof["controller"], TRACE.splitlines())
        self.assertEqual(verify_trace("\n".join(proof["controller"])), verify_trace(TRACE))
        self.assertEqual(verify_guard("\n".join(proof["guard"]),1), verify_guard(console,1))

    def test_guard_must_agree_with_controller(self):
        log = "RMX_UFS_GUARD init-flag idn=01\nRMX_UFS_GUARD query-denied op=04 idn=03"
        self.assertEqual(verify_guard(log, 1)["blocked_write_attributes"], {"03": 1})
        for bad, count in ((log, 2), (log.replace("01", "02"), 1), (log.splitlines()[0], 1),
                           (log.replace("op=04", "op=06"), 1), ("", 0)):
            with self.assertRaises(ValueError):
                verify_guard(bad, count)

    def test_trace_is_fail_closed(self):
        self.assertEqual(verify_trace(TRACE)["read_commands"], {"0": 1, "1": 1})
        third = TRACE + "ufs_exec_scsi_cmd slot 9, lun 0x2, opcode 0x28\n"
        self.assertEqual(verify_trace(third, 3)["read_commands"]["2"], 1)
        with self.assertRaises(ValueError):
            verify_trace(TRACE, 3)
        with self.assertRaises(ValueError):
            verify_trace(third, 2)
        for invalid in ("", TRACE.replace("lun 0x1", "lun 0x0"), TRACE + "ufs_exec_scsi_cmd bad",
                        TRACE.replace("0x6", "0x4"), TRACE.replace("lun 0x1", "lun 0x2"),
                        *(TRACE + f"ufs_exec_scsi_cmd slot 1, lun 0x0, opcode 0x{op:x}\n"
                          for op in (0x0a, 0x2a, 0x42, 0x55, 0x8a, 0x93, 0xaa, 0xff))):
            with self.assertRaises(ValueError):
                verify_trace(invalid)

    def test_guest_must_prove_content_and_access(self):
        units = [dict(sha256=c * 64, partitions=[]) for c in ("a", "b")]
        log = (f"RMX_UFS_DISK sda lun=1 parts=0\nRMX_UFS_HASH sda {'b'*64}\n"
               f"RMX_UFS_DISK sdb lun=0 parts=0\nRMX_UFS_HASH sdb {'a'*64}\n"
               "RMX_UFS_OK devices=2 ro=1\nRMX_UFS_ADB_BEGIN\n2000\n"
               f"{RELEASE}\nsda:ro:denied\nsdb:ro:denied\nUFS_DONE\n{OK.decode()}\n")
        self.assertTrue(guest_check(log, units)["shell_raw_reads_denied"])
        for source, invalid in (("2000", "0"), ("denied", "ok"), ("b"*64, "a"*64),
                                ("lun=1", "lun=0"), ("parts=0", "parts=2"), ("ro=1", "ro=0"),
                                ("RMX_TEST_OK", "RMX_TEST_FAIL")):
            with self.assertRaises(ValueError):
                guest_check(log.replace(source, invalid), units)

    def test_sparse_partition_must_not_be_renumbered(self):
        units = [dict(sha256=c * 64, partitions=[]) for c in ("a", "b", "c")]
        units[2]["partitions"].append(dict(number=128, sha256="d"*64))
        log = "".join(f"RMX_UFS_DISK sd{d} lun={n} parts={int(n==2)}\nRMX_UFS_HASH sd{d} {h*64}\n"
                      for d, n, h in (("a", 0, "a"), ("b", 2, "c"), ("c", 1, "b")))
        log += (f"RMX_UFS_HASH sdb128 {'d'*64}\nRMX_UFS_OK devices=4 ro=1\nRMX_UFS_ADB_BEGIN\n"
                f"2000\n{RELEASE}\nsda:ro:denied\nsdb:ro:denied\nsdb128:ro:denied\n"
                f"sdc:ro:denied\nUFS_DONE\n{OK.decode()}\n")
        self.assertEqual(guest_check(log, units)["lun_by_disk"]["sdb"], 2)
        for bad in ("sdb1", "sdb0128", "sdc128", "sdb129"):
            with self.assertRaises(ValueError):
                guest_check(log.replace("sdb128", bad), units)


if __name__ == "__main__":
    unittest.main()
