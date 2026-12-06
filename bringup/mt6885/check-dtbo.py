#!/usr/bin/env python3
"""Verify the OEM overlay's external-reference contract with libfdt."""
import argparse
import ctypes
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory

from fdt import dts, read_fdt

HERE = Path(__file__).resolve().parent
MARKER = "realme,diagnostic-dt-marker"
MARKER_VALUE = b"rmx2121-dt-boot-contract\0"


def dt_string(raw):
    if not raw.endswith(b"\0") or b"\0" in raw[:-1]:
        raise ValueError("expected an FDT string")
    return raw[:-1].decode("ascii")


def ensure(tree, path):
    if path not in tree:
        ensure(tree, path.rsplit("/", 1)[0] or "/")
        tree[path] = {}
    return tree[path]


def test_inputs(contract):
    base, overlay = {"/": {}, "/__symbols__": {}}, {"/": {}}
    fragments = contract["fragments"]
    for fragment, row in fragments.items():
        ensure(base, row["target"])
        props = ensure(overlay, fragment)
        if row["selector"] == "target-path":
            props["target-path"] = row["target"]
        ensure(overlay, fragment + "/__overlay__")
    overlay["/__fixups__"] = {}

    locations = set()
    for name, row in contract["external_fixups"].items():
        target = row["target"]
        base["/__symbols__"][name] = target
        ensure(base, target)["phandle"] = struct.pack(">I", row["phandle"])
        references = []
        for path, prop, offset in row["references"]:
            if (path, prop, offset) in locations or offset < 0 or offset % 4:
                raise ValueError("duplicate or unaligned fixup")
            locations.add((path, prop, offset))
            references.append(f"{path}:{prop}:{offset}")
            props = ensure(overlay, path)
            value = bytearray(props.get(prop, b""))
            value.extend(b"\0" * max(0, offset + 4 - len(value)))
            value[offset:offset + 4] = b"\xff" * 4
            props[prop] = bytes(value)
        overlay["/__fixups__"][name] = "\0".join(references).encode("ascii") + b"\0"
    for row in contract["status_overrides"]:
        props = ensure(base, row["path"])
        if row["base"] != "<absent>":
            props["status"] = row["base"]
        for path, value in row["writes"]:
            ensure(overlay, path)["status"] = value
    return base, overlay, locations


def destination(contract, path):
    fragment = "/" + path.split("/")[1]
    prefix = fragment + "/__overlay__"
    if path != prefix and not path.startswith(prefix + "/"):
        raise ValueError(f"fixup outside fragment payload: {path}")
    target = contract["fragments"][fragment]["target"]
    return (target.rstrip("/") + path[len(prefix):]) or "/"


def require(ok, message):
    if not ok:
        raise ValueError(message)


def overlay_output(path):
    # The locally available MinGW fdtoverlay writes stdout-format newlines to
    # named outputs in Windows text mode. Keep raw inputs untouched.
    if os.name == "nt":
        data = path.read_bytes()
        if len(data) >= 8 and len(data) != int.from_bytes(data[4:8], "big"):
            unexpanded = data.replace(b"\r\n", b"\n")
            if len(unexpanded) == int.from_bytes(unexpanded[4:8], "big"):
                path.write_bytes(unexpanded)
    return read_fdt(path)


def exact_apply(base, overlay, output, library_path):
    lib = ctypes.CDLL(str(library_path))
    lib.fdt_open_into.argtypes = ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int
    lib.fdt_overlay_apply.argtypes = ctypes.c_void_p, ctypes.c_void_p
    lib.fdt_pack.argtypes = (ctypes.c_void_p,)
    base_data, overlay_data = base.read_bytes(), overlay.read_bytes()
    dst = ctypes.create_string_buffer(len(base_data) + len(overlay_data) + (1 << 20))
    src = ctypes.create_string_buffer(base_data)
    dto = ctypes.create_string_buffer(overlay_data)
    require(lib.fdt_open_into(src, dst, len(dst)) == 0, "libfdt cannot open the OEM base")
    require(lib.fdt_overlay_apply(dst, dto) == 0, "libfdt cannot apply the OEM overlay")
    require(lib.fdt_pack(dst) == 0, "libfdt cannot pack the OEM merge")
    output.write_bytes(dst.raw[:int.from_bytes(dst.raw[4:8], "big")])


def verify_originals(args, contract, scratch):
    paths = {"base.dtb": args.oem_base, "overlay-5.dtbo": args.oem_overlay}
    for label, path in paths.items():
        require(sha256(path.read_bytes()).hexdigest() == contract["source_sha256"][label],
                f"{label} differs from the reviewed OEM component")
    base, _ = read_fdt(args.oem_base)
    overlay, _ = read_fdt(args.oem_overlay)
    expected_fixups = contract["external_fixups"]
    require(overlay["/__fixups__"].keys() == expected_fixups.keys(), "OEM symbol set differs")
    for name, row in expected_fixups.items():
        refs = "\0".join(f"{p}:{k}:{o}" for p, k, o in row["references"]) + "\0"
        target = row["target"]
        require(overlay["/__fixups__"][name] == refs.encode("ascii")
                and dt_string(base["/__symbols__"][name]) == target
                and base[target]["phandle"] == struct.pack(">I", row["phandle"]),
                f"projected reference differs from OEM: {name}")
        for path, key, offset in row["references"]:
            require(overlay[path][key][offset:offset + 4] == b"\xff" * 4,
                    "OEM overlay reference does not use the expected placeholder")
    for fragment, row in contract["fragments"].items():
        if row["selector"] == "target-path":
            require(dt_string(overlay[fragment]["target-path"]) == row["target"],
                    "OEM fragment target-path differs")
        else:
            require(overlay[fragment]["target"] == b"\xff" * 4, "OEM fragment target differs")
    merged = scratch / "local-oem-merged.dtb"
    if args.libfdt:
        exact_apply(args.oem_base, args.oem_overlay, merged, args.libfdt)
    else:
        subprocess.run([args.fdtoverlay, "-i", str(args.oem_base), "-o", str(merged),
                        str(args.oem_overlay)], check=True, capture_output=True)
    after, _ = read_fdt(merged)
    minimal = scratch / "minimal-reference.dtb"
    if args.libfdt:
        try:
            exact_apply(minimal, args.oem_overlay, scratch / "oem-negative.dtb", args.libfdt)
        except ValueError as error:
            require(str(error) == "libfdt cannot apply the OEM overlay", str(error))
        else:
            raise ValueError("OEM overlay unexpectedly applied to the minimal draft")
    for row in contract["status_overrides"]:
        actual = base[row["path"]].get("status")
        require(row["base"] == (dt_string(actual) if actual else "<absent>")
                and dt_string(after[row["path"]]["status"]) == row["overlay_result"],
                f"OEM status transition differs: {row['path']}")
        for path, value in row["writes"]:
            require(dt_string(overlay[path]["status"]) == value, "OEM status write differs")
    return {"merged_nodes": len(after), "merged_properties": sum(map(len, after.values())),
            "merged_sha256": sha256(merged.read_bytes()).hexdigest(),
            "all_projected_metadata_rechecked": True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dtc", default="dtc")
    parser.add_argument("--fdtoverlay", default="fdtoverlay")
    parser.add_argument("--oem-base", type=Path)
    parser.add_argument("--oem-overlay", type=Path)
    parser.add_argument("--libfdt", type=Path, help="Use this native library for exact OEM inputs")
    args = parser.parse_args()
    if bool(args.oem_base) != bool(args.oem_overlay):
        parser.error("provide both exact OEM components, or neither")
    raw = (HERE / "dtbo-index5-contract.json").read_bytes()
    contract = json.loads(raw)
    base, overlay, locations = test_inputs(contract)
    require((len(contract["external_fixups"]), len(locations), len(contract["fragments"]),
             len(contract["status_overrides"])) == (58, 177, 89, 29),
            "the index 5 contract is incomplete")
    with TemporaryDirectory(prefix="rmx2121-dtbo-") as scratch_name:
        scratch = Path(scratch_name)

        def compile_dts(name, source):
            text, binary = scratch / (name + ".dts"), scratch / (name + ".dtb")
            text.write_text(source, encoding="ascii")
            subprocess.run([args.dtc, "-I", "dts", "-O", "dtb", "-o", str(binary), str(text)],
                           check=True, capture_output=True)
            return binary

        def apply(base_dtb, output):
            return subprocess.run([args.fdtoverlay, "-i", str(base_dtb), "-o", str(output),
                                   str(overlay_dtb)], capture_output=True)

        overlay_dtb = compile_dts("projection-overlay", dts(overlay))
        minimal = compile_dts("minimal-reference", (HERE / "rmx2121cn-minimal-draft.dts").read_text())
        filtered, _ = read_fdt(minimal)
        require(not (filtered.get("/__symbols__", {}).keys() & contract["external_fixups"].keys()),
                "minimal base now contains OEM symbols; reassess the negative control")
        negative = apply(minimal, scratch / "should-not-merge.dtb")
        require(negative.returncode != 0 and b"FDT_ERR_" in negative.stderr,
                "libfdt did not reject the base missing all OEM symbols")

        base_dtb = compile_dts("projection-base", dts(base))
        output = scratch / "projection-merged.dtb"
        result = apply(base_dtb, output)
        require(result.returncode == 0, f"projected base and overlay failed: {result.stderr.decode()}")
        merged, _ = overlay_output(output)
        resolved = {}
        fragment_targets = set()
        for row in contract["external_fixups"].values():
            for path, prop, offset in row["references"]:
                if prop == "target" and path in contract["fragments"]:
                    require(offset == 0 and contract["fragments"][path]["target"] == row["target"],
                            f"incorrect selector reference: {path}")
                    fragment_targets.add(path)
                else:
                    resolved[(path, prop, offset)] = row["phandle"]

        # Fragments can write the same property. Compare the final effective payload.
        effective = {}
        for fragment in contract["fragments"]:
            payload = fragment + "/__overlay__"
            for path, props in overlay.items():
                if path != payload and not path.startswith(payload + "/"):
                    continue
                for key, data in props.items():
                    if isinstance(data, str):
                        data = data.encode("ascii") + b"\0"
                    patched = bytearray(data)
                    for offset in range(0, len(data), 4):
                        handle = resolved.get((path, key, offset))
                        if handle is not None:
                            struct.pack_into(">I", patched, offset, handle)
                    effective[destination(contract, path), key] = bytes(patched)
        for (path, prop), value in effective.items():
            require(merged[path].get(prop) == value, f"merged value differs for {path}:{prop}")
        for row in contract["status_overrides"]:
            require(dt_string(merged[row["path"]]["status"]) == row["overlay_result"],
                    f"status differs after overlay: {row['path']}")
        require(len(fragment_targets) == sum(r["selector"] == "target"
                                             for r in contract["fragments"].values()),
                "one or more external target selectors were not verified")

        base["/"][MARKER] = dt_string(MARKER_VALUE)
        marker_base = compile_dts("projection-marker", dts(base))
        marker_out = scratch / "projection-marker-merged.dtb"
        require(apply(marker_base, marker_out).returncode == 0, "marker base did not merge")
        with_marker, _ = overlay_output(marker_out)
        require(with_marker["/"].pop(MARKER) == MARKER_VALUE and with_marker == merged,
                "the root marker did not survive as the only DT difference")

        report = {"schema_version": 1, "passed": True, "overlay_index": 5,
                  "dtc_version": subprocess.check_output([args.dtc, "--version"], text=True).strip(),
                  "contract_sha256": sha256(raw).hexdigest(),
                  "external_symbols": len(contract["external_fixups"]), "external_fixups": len(locations),
                  "external_target_selectors": len(fragment_targets),
                  "resolved_payload_properties": len(effective),
                  "fragments": len(contract["fragments"]),
                  "status_overrides": len(contract["status_overrides"]),
                  "minimal_base_rejected": True, "projected_base_applied": True,
                  "root_marker_only_difference": True,
                  "oem_exact_host_apply": (verify_originals(args, contract, scratch)
                                           if args.oem_base else None),
                  "bootloader_execution_verified": False}
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    main()
