#!/usr/bin/env python3
"""Check the observation matcher. The original DTB is never sent to CI."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "mt6885"))
from fdt import dts, read_fdt

HOST = "/ufshci@11270000"
PHY = "/ufs_mphy@11fa0000"
TOP = "/topckgen@10000000"
APMIXED = "/apmixed@1000c000"
INFRA = "/infracfg_ao@10001000"
WRAP = "/pwrap@10026000"
PMIC = WRAP + "/mt6359-pmic"
LDO = PMIC + "/mt6359regulator"
VCC = LDO + "/ldo_vemc"
CLOCKS = ("ufs-clk", "ufs-unipro-clk", "ufs-mp-clk", "ufs-crypto-clk", "ufs-vendor-crypto-clk-mux",
          "ufs-vendor-crypto-normal-parent-clk", "ufs-vendor-crypto-perf-parent-clk")
ABSENT = {HOST: ("status", "interrupt-parent", "interrupts-extended", "phys", "iommus", "power-domains",
                 "resets", "vccq-supply", "vccq2-supply"),
          PHY: ("status", "#phy-cells", "clocks"), TOP: ("status",), INFRA: ("status",), VCC: ("status",),
          APMIXED: ("status",)}


def cells(*args):
    return struct.pack(">" + "I" * len(args), *args)


def strings(*args):
    return ("\0".join(args) + "\0").encode("ascii")


def synthetic(infra=71, top=101, vcc=39, *, hci=False):
    # A miniature public OEM binding fixture with arbitrary phandle numbers.
    tree = {
        "/": {"#address-cells": cells(2), "#size-cells": cells(2)},
        INFRA: {"compatible": strings("mediatek,infracfg_ao", "syscon"), "reg": cells(0, 0x10001000, 0, 4096),
                "#clock-cells": cells(1), "phandle": cells(infra)},
        TOP: {"compatible": strings("mediatek,topckgen", "syscon"), "reg": cells(0, 0x10000000, 0, 4096),
              "#clock-cells": cells(1), "phandle": cells(top)},
        WRAP: {"compatible": strings("mediatek,mt6885-pwrap"),
               "reg": cells(0, 0x10026000, 0, 4096, 0, 0x10028000, 0, 4096)},
        PMIC: {"compatible": strings("mediatek,mt6359-pmic")}, LDO: {},
        VCC: {"regulator-name": strings("vemc"), "phandle": cells(vcc)},
        HOST: {"compatible": strings("mediatek,ufshci"), "reg": cells(0, 0x11270000, 0, 0x2300),
               "interrupts": cells(0, 105, 4), "lanes-per-direction": cells(2),
               "vcc-supply": cells(vcc), "vcc-fixed-regulator": b"", "freq-table-hz": cells(*([0] * 14)),
               "clock-names": strings(*CLOCKS),
               "clocks": cells(infra, 80, infra, 63, infra, 65, infra, 81, top, 50, top, 106, top, 76)},
        PHY: {"compatible": strings("mediatek,ufs_mphy"), "reg": cells(0, 0x11fa0000, 0, 0xc000)},
    }
    if hci:
        tree[APMIXED] = {"compatible": strings("mediatek,apmixed", "syscon"), "reg": cells(0, 0x1000c000, 0, 0xe00)}
    return tree


def expected_for(tree, *, hci=False):
    handles = [struct.unpack(">I", tree[p]["phandle"])[0] for p in (INFRA, TOP, VCC)]
    if len(set(handles)) != 3 or not all(0 < h < 0xffffffff for h in handles):
        raise ValueError("bad provider phandle")
    for h in handles:
        if sum(n.get("phandle") == cells(h) for n in tree.values()) != 1:
            raise ValueError("ambiguous provider phandle")
    expected = synthetic(*handles, hci=hci)
    for path, props in expected.items():
        if path not in tree:
            raise ValueError(f"missing {path}")
        for prop, value in props.items():
            if tree[path].get(prop) != value:
                raise ValueError(f"unexpected {path} {prop}")
        if set(tree[path]).intersection(ABSENT.get(path, ())):
            raise ValueError(f"conflicting resources at {path}")
    return expected


def mutation(blob, path, key, value, byte=0):
    # Locate a property by its actual structure token and its name table
    # entry. Never replace matching data elsewhere in a captured tree.
    _, _, struct_off, names, _, _, _, _, nstr, ndata = struct.unpack_from(">10I", blob)
    data = blob[struct_off:struct_off + ndata]
    marker = cells(1) + path.rsplit("/", 1)[1].encode() + b"\0"
    if data.count(marker) != 1:
        raise ValueError("ambiguous node")
    pos = (data.index(marker) + len(marker) + 3) & ~3
    while pos + 12 <= len(data):
        kind, size, offset = struct.unpack_from(">III", data, pos)
        if kind == 4:
            pos += 4
            continue
        if kind != 3 or offset >= nstr:
            break
        name = blob[names+offset:blob.index(b"\0", names+offset)]
        if name == key.encode():
            if data[pos+12:pos+12+size] != value:
                raise ValueError("property differs from selected fixture")
            out = bytearray(blob)
            if size:
                if not 0 <= byte < size:
                    raise ValueError("mutation offset outside property")
                out[struct_off + pos + 12 + byte] ^= 1
            else:
                out[struct_off+pos:struct_off+pos+12] = cells(4, 4, 4)
            return out
        pos += 12 + ((size + 3) & ~3)
    raise ValueError(f"property not found at {path} {key}")


def corruptions(blob, expected):
    for path, props in expected.items():
        if path == "/":
            continue
        for name, value in props.items():
            if name in ("clocks", "freq-table-hz", "reg", "interrupts"):
                offsets = range(3, len(value), 4)
            elif name == "clock-names":
                offsets = [0] + [i+1 for i, v in enumerate(value[:-1]) if not v]
            else:
                offsets = [len(value)-1 if len(value) == 4 else 0]
            for off in offsets:
                yield f"{path} {name} {off}", mutation(blob, path, name, value, off)


def exercise(checker, tree_path, tmp, virtual, previous=None, *, hci=False):
    tree, reservations = read_fdt(tree_path)
    expected = expected_for(tree, hci=hci)
    raw = tree_path.read_bytes()
    check = str(checker.resolve())

    def run(path, code, label):
        done = subprocess.run([check, path, "--match-ufs-only"], capture_output=True, timeout=10)
        if done.returncode != code:
            raise ValueError(f"matcher result {done.returncode} for {label}, expected {code}")

    run(tree_path, 0, "original")
    rejected = 0
    bad = tmp / "changed.dtb"
    for label, blob in corruptions(raw, expected):
        bad.write_bytes(blob)
        run(bad, 7, label)
        rejected += 1
    report = dict(synthetic=virtual, match=True, rejected_mutations=rejected, device_access=False)
    if not virtual:
        result = tmp / "converted.dtb"
        subprocess.run([check, tree_path, result], check=True, capture_output=True, timeout=10)
        new, new_reservations = read_fdt(result)
        if reservations != new_reservations or any(tree[p] != new[p] for p in expected.keys() - {"/"}):
            raise ValueError("unexpected change to UFS or provider nodes")
        if previous:
            before = tmp / "baseline.dtb"
            subprocess.run([previous.resolve(), tree_path, before], check=True, capture_output=True, timeout=10)
            if before.read_bytes() != result.read_bytes():
                raise ValueError("FDT differs from stable USB/watchdog baseline")
            report["identical_to_baseline"] = True
        report["transformed_sha256"] = hashlib.sha256(result.read_bytes()).hexdigest()
    else:
        conflicts = 0
        for path, keys in ABSENT.items():
            if path not in expected:
                continue
            for key in keys:
                nodes = synthetic(hci=hci)
                nodes[path][key] = cells(1)
                compile_fixture(nodes, bad)
                run(bad, 7, f"unexpected {path} {key}")
                conflicts += 1
        report["rejected_conflicts"] = conflicts
    return report


def compile_fixture(nodes, path):
    subprocess.run(["dtc", "-q", "-I", "dts", "-O", "dtb", "-o", path], input=dts(nodes).encode(), check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checker", type=Path, required=True)
    parser.add_argument("--baseline-checker", type=Path)
    parser.add_argument("--hci", action="store_true", help="also require the MT6885 APMIXEDSYS resource")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--dtb", type=Path)
    group.add_argument("--synthetic", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        dtb = args.dtb
        if args.synthetic:
            dtb = tmp / "fixture.dtb"
            compile_fixture(synthetic(hci=args.hci), dtb)
        print(json.dumps(exercise(args.checker, dtb, tmp, args.synthetic, args.baseline_checker, hci=args.hci)))


if __name__ == "__main__":
    main()
