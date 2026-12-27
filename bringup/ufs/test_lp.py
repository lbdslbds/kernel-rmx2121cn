import binascii
import io
import struct
import unittest

from fixture import DENSE_CASE, LP_CASE, LP_INDEX, BS, dense_layout, make_unit
from lp_fixture import META_BYTES, MIB, PARTS, PAGE, SIZE, SLOT, marker, metadata
from lp_layout import checksum, crc32c, filesystem_header, first_stage, inspect, parse_slot
from qemu_lab import verify_aliases, verify_mappings, verify_streams


class LogicalPartitions(unittest.TestCase):
    def test_binary_adb_stream_evidence(self):
        log, volumes = "", []
        for name, _, _, _ in PARTS:
            data = marker(name)
            value = checksum(data).hex()
            volumes.append(dict(name=name, file_sha256=value))
            log += f"RMX_LP_STREAM {name} bytes={len(data)} packets=2048 sha256={value}\n"
        lp = dict(volumes=volumes)
        streams = verify_streams(log,lp)
        self.assertEqual(sum(v["bytes"] for v in streams), 10*MIB + 2*(65536+14*8192))
        for bad in (log.splitlines()[0], log*2, log.replace("packets=2048","packets=1"),
                    log.replace("vendor_lab","system_lab"), log.replace("bytes=","bytes=1"),
                    log.replace(streams[0]["sha256"], "0"*64)):
            with self.assertRaises(ValueError):
                verify_streams(bad,lp)

    def test_by_name_requires_each_exact_alias_on_correct_node(self):
        names = [name for name, start, length in dense_layout()]
        unit = dict(partitions=[dict(name=name, number=i) for i, name in enumerate(names, 1)])
        aliases = [f"oplusreserve{i}" for i in range(1,7)] + ["oplus_custom"]
        log = "".join(f"RMX_ALIAS {names[i]} {v} sdb{i+1}\n" for i, v in enumerate(aliases))
        log += "RMX_NAMES_OK raw=64 aliases=7 rejected=3 exact=1\nLP_DONE\n"
        log += "".join(f"{name}:denied\n" for name in sorted(names+aliases)) + "NAMES_DONE\n"
        self.assertEqual(verify_aliases(log,unit,"sdb")["denied_paths"], 71)
        for old, bad in (("sdb7","sdc7"), ("opporeserve10","oplusreserve10"), ("exact=1","exact=0"),
                         ("oplus_custom:denied","oplus_custom:ok"), ("oplusreserve2:denied\n","")):
            with self.assertRaises(ValueError):
                verify_aliases(log.replace(old, bad),unit,"sdb")

    def test_reject_missing_guest_evidence(self):
        info = {"volumes": [dict(name=name, filesystem=kind, image_sha256=str(i)*64,
                                 file_sha256=str(i+2)*64, extent_count=len(starts))
                            for i, (name, kind, _, starts) in enumerate(PARTS)]}
        log = "RMX_LP_OK metadata=verified volumes=2 ro=1\n"
        for i, v in enumerate(info["volumes"]):
            log += (f"RMX_LP_DENIED dm-{i} pwrite=EPERM\nRMX_UFS_HASH dm-{i} {v['image_sha256']}\n"
                    f"RMX_LP_MOUNT {v['name']} {v['filesystem']} extents={v['extent_count']} ro=1\n")
        log += ("RMX_LP_ADB_BEGIN\n2000\ndm-0:ro:denied\ndm-1:ro:denied\n"
                + "".join(f"{v['file_sha256']}  /{v['name']}/probe.bin\n" for v in info["volumes"])
                + "LP_DONE\n")
        verify_mappings(log, info)
        for token in ("EPERM", "dm-1:ro:denied", "extents=5", "metadata=verified", "3"*64, "0"*64):
            with self.assertRaises(ValueError):
                verify_mappings(log.replace(token, "bad"), info)

    def test_first_stage_does_not_count_bind_or_fallback_twice(self):
        rows = ["system /system erofs ro wait,logical,first_stage_mount,avb=vbmeta_system",
                "system /system ext4 ro wait,logical,first_stage_mount",
                "example /mnt/vendor/example ext4 ro logical,nofail,first_stage_mount",
                "/mnt/vendor/example /example none ro,bind wait,nofail"]
        partitions = [dict(name="system", signature="erofs"), dict(name="example", signature="ext4")]
        result = first_stage(rows, partitions)
        self.assertEqual(result["matches"], 2)
        self.assertEqual(result["matching_avb_directives"], 1)
        self.assertEqual(result["unique_targets"], 2)
        self.assertFalse(result["verified_boot_tested"])
        with self.assertRaises(ValueError):
            first_stage(rows + rows[:1], partitions)
        with self.assertRaises(ValueError):
            first_stage([rows[0].replace(" ro ", " rw ")], partitions)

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

    def test_super_at_sparse_gpt_indices(self):
        payload = metadata().ljust(SIZE, b"\0")
        sparse = {k: n for k, n in LP_INDEX.items() if k != DENSE_CASE}
        self.assertEqual(list(sparse.values()), [1, 64, 128])
        for case, number in sparse.items():
            disk, unit = make_unit(2, case, payload)
            self.assertEqual(unit["partitions"][0]["number"], number)
            table = disk[2*BS:6*BS]
            self.assertEqual(table, disk[-5*BS:-BS])
            self.assertEqual(struct.unpack_from("<I", disk, BS+88)[0], binascii.crc32(table))
            self.assertEqual([i+1 for i in range(128) if any(table[i*128:(i+1)*128])], [number])
            self.assertEqual(table[(number-1)*128+56:number*128].decode("utf-16le").rstrip("\0"), "super")
            self.assertEqual(disk[256*BS:256*BS+SIZE], payload)

    def test_dense_gpt_and_legacy_floor(self):
        payload = metadata().ljust(SIZE, b"\0")
        disk, unit = make_unit(2, DENSE_CASE, payload)
        self.assertEqual([p["number"] for p in unit["partitions"]], list(range(1, 65)))
        self.assertEqual(len({p["name"] for p in unit["partitions"]}), 64)
        self.assertEqual(unit["partitions"][-1]["name"], "super")
        self.assertEqual(struct.unpack_from("<Q", disk, BS + 40)[0], 34)
        self.assertEqual(disk[BS+56:BS+72], bytes(16))
        self.assertEqual(disk[-BS+56:-BS+72], bytes(16))
        table = disk[2*BS:6*BS]
        self.assertEqual(table, disk[-8*BS:-4*BS])
        self.assertEqual(binascii.crc32(table), struct.unpack_from("<I", disk, BS+88)[0])
        last = 5
        for p in unit["partitions"]:
            start, end = struct.unpack_from("<QQ", table, 128*(p["number"]-1)+32)
            self.assertGreater(start, last)
            self.assertEqual((start, end-start+1), (p["first_lba"], p["blocks"]))
            last = end
        self.assertLess(last, len(disk)//BS-8)
        self.assertEqual(disk[256*BS:256*BS+SIZE], payload)

    def test_superblock_bounds_and_checksums(self):
        self.assertEqual(crc32c(b"123456789") ^ 0xffffffff, 0xe3069283)
        erofs = bytearray(3072)
        struct.pack_into("<IIIB", erofs, 0, 0xe0f5e1e2, 0, 1, 12)
        struct.pack_into("<I", erofs, 36, 2)
        struct.pack_into("<IHH", erofs, 80, 3, 1, 0)
        struct.pack_into("<I", erofs, 4, crc32c(erofs))
        ext4 = bytearray(3072)
        struct.pack_into("<I", ext4, 4, 2)
        struct.pack_into("<I", ext4, 24, 2)
        ext4[56:58] = b"\x53\xef"
        struct.pack_into("<I", ext4, 100, 0x4400)
        ext4[373] = 1
        struct.pack_into("<I", ext4, 1020, crc32c(ext4[:1020]))
        self.assertTrue(filesystem_header(ext4, 8192)["ext4"]["shared_blocks"])
        self.assertEqual(filesystem_header(erofs, 8192)["erofs"]["compression_mask"], 1)
        for blob, fs in ((erofs, "erofs"), (ext4, "ext4")):
            self.assertTrue(filesystem_header(blob, 8192)[fs]["checksum_verified"])
            with self.assertRaisesRegex(ValueError, "outside logical"):
                filesystem_header(blob, 4096)
            blob[999] ^= 1
            with self.assertRaisesRegex(ValueError, "checksum"):
                filesystem_header(blob, 8192)
        self.assertEqual(filesystem_header(bytes(3072), 4096), {"signature": "unrecognized"})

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
