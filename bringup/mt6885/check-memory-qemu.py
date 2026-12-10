#!/usr/bin/env python3
"""Run pinned ACK with synthetic virt FDTs carrying the RMX2121 memory geometry."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

from fdt import children, dts, read_fdt

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
RESERVED = "/reserved-memory"
LOG_ENTRY = re.compile(
    r"OF: reserved mem: (0x[0-9a-f]+)\.\.(0x[0-9a-f]+) \((\d+) KiB\) "
    r"(nomap|map) (non-reusable|reusable) (\S+)\s*$")
OF_FAILURE = re.compile(
    r"failed to (?:allocate|reserve) memory|OVERLAP DETECTED|compatible matching fail|"
    r"unsupported node format|not enough space for all defined regions", re.IGNORECASE)


def load(path):
    return json.loads(path.read_bytes())


def require(value, message):
    if not value:
        raise ValueError(message)


def serialize(properties):
    selection = {}
    for name in ("reg", "size", "alignment", "alloc-ranges"):
        if name in properties:
            cells = [int(value, 16) for value in properties[name]]
            selection[name] = struct.pack(">" + "I" * len(cells), *cells)
    for name in ("no-map", "reusable"):
        if properties.get(name):
            selection[name] = b""
    for name in ("compatible", "status"):
        if name in properties:
            selection[name] = b"\0".join(s.encode("ascii") for s in properties[name]) + b"\0"
    return selection


def intervals(raw):
    return [(start, start + size) for start, size in struct.iter_unpack(">QQ", raw)]


def read_console(path):
    found = {}
    for line in path.read_text(errors="replace").splitlines():
        if "OF: reserved mem:" in line and OF_FAILURE.search(line):
            raise ValueError("kernel reported an OF reservation failure: " + line.strip())
        match = LOG_ENTRY.search(line)
        if not match:
            continue
        name = RESERVED + "/" + match[6]
        start, end = int(match[1], 16), int(match[2], 16) + 1
        require(name not in found and start < end and int(match[3]) == (end - start) // 1024,
                f"duplicate or malformed OF reservation log: {name}")
        found[name] = {"start": start, "end": end, "no_map": match[4] == "nomap"}
    return found


def check_layout(found, expected, mode):
    require(found.keys() == expected.keys(), f"{mode} did not log exactly its expected OF reservations")
    require(sum(p["no_map"] for p in found.values()) ==
            sum("no-map" in props for props in expected.values()), f"{mode} no-map inventory differs")
    for key, props in expected.items():
        row = found[key]
        bounds = (row["start"], row["end"])
        require(row["no_map"] == ("no-map" in props), f"{mode} no-map differs for {key}")
        if "reg" in props:
            require([bounds] == intervals(props["reg"]), f"{mode} fixed interval differs for {key}")
        else:
            size = struct.unpack(">Q", props["size"])[0]
            align = struct.unpack(">Q", props["alignment"])[0]
            require(bounds[1] - bounds[0] == size and bounds[0] % align == 0
                    and any(left <= bounds[0] < bounds[1] <= right
                            for left, right in intervals(props["alloc-ranges"])),
                    f"{mode} request size/alignment/window differs for {key}")
    ordered = sorted((row["start"], row["end"], key) for key, row in found.items())
    for (_, previous_end, previous_key), (start, _, key) in zip(ordered, ordered[1:]):
        require(previous_end <= start, f"{mode} overlapping OF regions: {previous_key} and {key}")
    return {key: {"start": hex(row["start"]), "end_exclusive": hex(row["end"]),
                  "bytes": row["end"] - row["start"], "no_map": row["no_map"]}
            for key, row in found.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--initrd", type=Path, required=True)
    parser.add_argument("--model", type=Path, required=True)
    parser.add_argument("--relocation", type=Path)
    parser.add_argument("--apply-measured-layout", action="store_true")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    manifest = load(args.manifest)
    model = load(args.model)
    image_sha = manifest["files"]["Image"]["sha256"]
    mirror = manifest.get("measured_fdt_layout", {}).get("mirror_oem_console", False)
    if args.apply_measured_layout:
        file_hash = sha256(args.model.read_bytes()).hexdigest()
        require(manifest["measured_fdt_layout"]["mode"] == "qemu" and
                manifest["measured_fdt_layout"]["source_model_sha256"] == file_hash and args.relocation,
                "QEMU transform requires the matched layout build and relocation probe")
    else:
        require(image_sha == model["kernel_image_placement"]["sha256"],
                "QEMU image and memory replay used different kernels")
    relocation = load(args.relocation / "manifest.json") if args.relocation else None
    if relocation:
        require(relocation["ack"]["sha256"] == image_sha and relocation["kernel_release"] ==
                manifest["kernel_release"], "relocation wrapper contains a different ACK image")
    scenarios = load(HERE / "memblock-scenarios.json")
    memory_mib = scenarios["qemu_guest_ram_mib"]
    inputs = load(HERE / "evidence-map.json")["reserved_memory_mapping"]
    fixtures = []
    for item in inputs:
        props = item["source_hardware_properties"]
        if args.apply_measured_layout or props.get("status", ["okay"])[0] in ("ok", "okay"):
            fixtures.append((item["source_path"], serialize(props)))

    with TemporaryDirectory(prefix="rmx2121-memory-qemu-") as temporary:
        scratch = Path(temporary)
        native = scratch / "qemu-virt.dtb"
        subprocess.run(["qemu-system-aarch64", "-machine", f"virt,gic-version=3,dumpdtb={native}",
                        "-accel", "tcg", "-cpu", "max", "-smp", "2", "-m", str(memory_mib),
                        "-nodefaults", "-display", "none", "-monitor", "none", "-serial", "none",
                        "-nic", "none"], check=True, timeout=45)
        baseline, mem_rsv = read_fdt(native)
        require(not mem_rsv and RESERVED not in baseline and b"linux,dummy-virt\0" in baseline["/"]["compatible"],
                "QEMU did not produce the expected generic virt tree")
        memory_nodes = [baseline[key] for key in children(baseline, "/")
                        if baseline[key].get("device_type") == b"memory\0"]
        expected_ram = tuple(int(bound, 16) for bound in scenarios["ram"])
        require(len(memory_nodes) == 1 and intervals(memory_nodes[0]["reg"]) == [expected_ram],
                "QEMU guest RAM does not match the intended address interval")
        args.out.mkdir(parents=True, exist_ok=True)
        results = {}
        modes = (("transformed",) if args.apply_measured_layout else
                 ("dynamic", "fixed", "fixed-relocated") if relocation else ("dynamic", "fixed"))
        for mode in modes:
            nodes = dict(baseline)
            nodes[RESERVED] = {"#address-cells": struct.pack(">I", 2),
                               "#size-cells": struct.pack(">I", 2), "ranges": b""}
            if mode == "transformed":
                nodes["/"] = {**nodes["/"], "realme,rmx2121-memory-test": b"rmx2121-virt-v1\0"}
            expected = {}
            for path, properties in fixtures:
                props = dict(properties)
                nodes[path] = props.copy()
                if props.get("status") == b"disabled\0":
                    continue
                if mode != "dynamic" and "size" in props:
                    candidate = model["qemu_fixed_window_candidate"][path]
                    start = int(candidate["start"], 16)
                    require(candidate["bytes"] == struct.unpack(">Q", props["size"])[0],
                            f"model request size differs for {path}")
                    props["reg"] = struct.pack(">QQ", start, candidate["bytes"])
                    for key in ("size", "alignment", "alloc-ranges"):
                        del props[key]
                expected[path] = props
                if mode != "transformed":
                    nodes[path] = props
            if mode == "transformed":
                original = expected[RESERVED + "/mblock-16-pstore"]
                [(pstore_start, pstore_end)] = intervals(original["reg"])
                console_start = 0x4d05f000
                console_end = 0x4d0df000 if mirror else 0x4d09f000
                require(pstore_start < console_start < console_end < pstore_end,
                        "console is outside the original pstore reservation")
                original["reg"] = struct.pack(">QQ", pstore_start, console_start - pstore_start)
                expected[RESERVED + "/ramoops@4d05f000"] = {
                    "reg": struct.pack(">QQ", console_start, console_end - console_start), "no-map": b""}
                expected[RESERVED + f"/pstore-tail@{console_end:x}"] = {
                    "reg": struct.pack(">QQ", console_end, pstore_end - console_end), "no-map": b""}
            source, binary = scratch / (mode + ".dts"), scratch / (mode + ".dtb")
            source.write_text(dts(nodes), encoding="ascii")
            built = subprocess.run(["dtc", "-I", "dts", "-O", "dtb", "-o", str(binary), str(source)],
                                   capture_output=True)
            (args.out / (mode + "-dtc.log")).write_bytes(built.stderr)
            require(built.returncode == 0, f"{mode} fixture did not compile")
            roundtrip, mem_rsv = read_fdt(binary)
            require(not mem_rsv and roundtrip == nodes, f"{mode} DT fixture changed during compilation")
            run_out = args.out / mode
            kernel = args.kernel
            boot_sha = image_sha
            if mode in ("fixed-relocated", "transformed"):
                kernel = args.relocation / "qemu-harness.Image"
                boot_sha = relocation["files"]["qemu-harness.Image"]["sha256"]
            subprocess.run([sys.executable, str(ROOT / "scripts/check-initramfs-qemu.py"),
                            "--kernel", str(kernel), "--initrd", str(args.initrd), "--out", str(run_out),
                            "--expected-kernel-sha256", boot_sha,
                            "--expected-release", manifest["kernel_release"],
                            "--virt-dtb", str(binary), "--memory-mib", str(memory_mib),
                            "--require-kmsg-markers", *(["--check-oem-consoles"] if mirror else [])], check=True)
            verification = load(run_out / "verification.json")
            require(verification["passed"] and verification["synthetic_virt_dtb_sha256"] ==
                    sha256(binary.read_bytes()).hexdigest(), f"{mode} QEMU verification differs")
            found = read_console(run_out / "console.log")
            if mode == "transformed":
                log = (run_out / "console.log").read_text(errors="replace")
                require("RMX618_LAYOUT: locked 12 measured ranges" in log and
                        "pstore: Registered ramoops as persistent store backend" in log,
                        "device-tree adaptor or console-only pstore did not initialize")
            results[mode] = {"qemu_pid1_passed": True, "of_reservations": check_layout(found, expected, mode),
                             "boot_image_sha256": boot_sha,
                             "synthetic_virt_dtb_sha256": verification["synthetic_virt_dtb_sha256"],
                             "console_sha256": verification["console_sha256"],
                             "idle_observation_seconds_reported": verification["idle_observation_seconds"],
                             "timestamped_kmsg_markers_required": verification["required_timestamped_kmsg_markers"]}
            if mirror:
                results[mode]["oem_consoles"] = verification["oem_consoles"]

    if args.apply_measured_layout:
        report = {"schema_version": 1, "passed": True, "kernel_sha256": image_sha,
                  "kernel_release": manifest["kernel_release"], "layouts": results,
                  "guest_ram_mib": memory_mib, "original_media_dt_on_phone": False,
                  "relocation_and_measured_transform_reached_pid1": True,
                  "pstore_backend_registered": True}
        (args.out / "verification.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(json.dumps({"passed": True, "layout": "transformed",
                          "of_reservations": len(results["transformed"]["of_reservations"])}))
        return
    if model["candidate_uses_direct_probe"]:
        old_bases = {path: int(record["start"], 16)
                     for path, record in model["oem_measured_preallocation_state"]["allocated"].items()}
    else:
        old_bases = model["historic_measured_bases"]
    dynamic_bases = results["dynamic"]["of_reservations"]
    changed_from_hardware = [path for path, start in old_bases.items()
                             if int(dynamic_bases[path]["start"], 16) != start]
    different_from_model = [path for path, result in model["with_ack_allocation_order_no_firmware"].items()
                            if dynamic_bases[path]["start"] != result["selected"]["start"]]
    fixed_dynamic_keys = model["qemu_fixed_window_candidate"]
    require(any(results["fixed"]["of_reservations"][path]["start"] != dynamic_bases[path]["start"]
                for path in fixed_dynamic_keys), "test layouts did not exercise different addresses")
    if relocation:
        require(results["fixed-relocated"]["of_reservations"] == results["fixed"]["of_reservations"],
                "relocation changed memory reservation results")
    report = {"schema_version": 1, "passed": True, "kernel_sha256": image_sha,
              "kernel_release": manifest["kernel_release"], "guest_ram_mib": memory_mib,
              "firmware_or_phone_executed": False, "qemu_virt_synthetic_tree": True,
              "dynamic_qemu_differed_from_confirmed_oem": changed_from_hardware,
              "dynamic_qemu_differed_from_ack_replay": different_from_model,
              "fixed_layout_uses_direct_probe": model["candidate_uses_direct_probe"],
              "fixed_layout_model_only_bases": model["unmeasured_model_only_bases"],
              "legacy_load_relocation_reached_pid1": "fixed-relocated" in results,
              "zmc_fixed_policy": "Keep entire request reserved, without OEM CMA semantics",
              "layouts": results}
    (args.out / "verification.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"passed": True, "fixed_reservations": len(results["fixed"]["of_reservations"]),
                      "dynamic_reservations": len(dynamic_bases),
                      "changed_from_confirmed_oem": changed_from_hardware,
                      "changed_from_model": different_from_model}))


if __name__ == "__main__":
    main()
