#!/usr/bin/env python3
"""Produce the diagnostic kernel's FDT matcher from the public probe evidence."""
import argparse
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
MARKER = "realme,rmx2121-memory-test"
MARKER_VALUE = "rmx2121-virt-v1"
FIXED_PATH = "/reserved-memory/"
MATCH_KEYS = ["reg", "ranges", "#address-cells", "#size-cells", "size", "alignment",
              "alloc-ranges", "no-map", "reusable", "compatible", "status",
              "linux,cma-default", "linux,dma-default"]


def load(path):
    return json.loads(path.read_bytes())


def byte_array(key, value):
    if key in ("no-map", "reusable"):
        if value is not True:
            raise ValueError("expected boolean FDT property")
        return b""
    if key in ("compatible", "status"):
        return b"".join(v.encode("ascii") + b"\0" for v in value)
    return b"".join(int(v, 16).to_bytes(4, "big") for v in value)


def c_bytes(data):
    return "{ " + ", ".join(f"0x{x:02x}" for x in data) + " }"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=Path, required=True)
    parser.add_argument("--mode", choices=("qemu", "phone", "phone-usb-probe"), required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--mirror-console", action="store_true")
    args = parser.parse_args()
    model = load(args.model)
    snapshot = model["oem_measured_preallocation_state"]
    if not model["candidate_uses_direct_probe"] or model["unmeasured_model_only_bases"]:
        raise ValueError("diagnostic fixed layout must be based on all twelve probe measurements")
    if model["ack_source"] != "846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef":
        raise ValueError("unexpected ACK source commit")
    regions = load(HERE / "evidence-map.json")["reserved_memory_mapping"]
    changes = model["qemu_fixed_window_candidate"]
    names = {row["source_path"].removeprefix(FIXED_PATH) for row in regions}
    if len(names) != 43 or len(changes) != 12:
        raise ValueError("incomplete reservation table")
    phone = args.mode != "qemu"
    seen = set()
    lines = [
        "/* Generated from the measured MT6885 memory contract. */",
        "#define RMX_LAYOUT_QEMU " + ("1" if args.mode == "qemu" else "0"),
        "#define RMX_LAYOUT_USB_POWER_PROBE " + ("1" if args.mode == "phone-usb-probe" else "0"),
        f'#define RMX_LAYOUT_FDT_PHYS {snapshot["fdt"]["start"]}ULL',
        "#define RMX_LAYOUT_FDT_MAX (512 * 1024)",
        f"#define RMX_LAYOUT_RAM_START {model['ram']['start']}ULL",
        f"#define RMX_LAYOUT_RAM_BYTES {model['ram']['bytes']}ULL",
        "#define RMX_LAYOUT_INITRD_START 0x47c80000ULL",
        "#define RMX_LAYOUT_INITRD_MAX 0x48b22000ULL",
        "#define RMX_LAYOUT_PSTORE_START 0x4d010000ULL",
        "#define RMX_LAYOUT_PSTORE_BYTES 0xe0000ULL",
        "#define RMX_LAYOUT_CONSOLE_START 0x4d05f000ULL",
        "#define RMX_LAYOUT_CONSOLE_BYTES 0x40000ULL",
        f"#define RMX_MIRROR_CONSOLE {int(args.mirror_console)}",
        f'#define RMX_LAYOUT_TEST_PROP "{MARKER}"',
        f'#define RMX_LAYOUT_TEST_VALUE "{MARKER_VALUE}"',
        "static const char *const rmx_checked_props[] __initconst = {",
    ]
    lines.extend('    "' + key + '",' for key in MATCH_KEYS)
    lines.append("};")
    for i, row in enumerate(regions):
        properties = row["source_hardware_properties"]
        for j, (key, value) in enumerate(properties.items()):
            if key not in MATCH_KEYS:
                raise ValueError(f"unsupported evidence property {key}")
            data = byte_array(key, value)
            if row["status_encoding_normalized"] and key == "status" and phone:
                # One vendor property has length four. Compare the bytes before normalizing it.
                data = data.removesuffix(b"\0")
            if data:
                lines.append(f"static const u8 rmx_p{i}_{j}[] __initconst = {c_bytes(data)};")
        lines.append(f"static const struct rmx_property rmx_props{i}[] __initconst = {{")
        for j, (key, value) in enumerate(properties.items()):
            if byte_array(key, value):
                lines.append(f'    {{ "{key}", rmx_p{i}_{j}, sizeof(rmx_p{i}_{j}) }},')
            else:
                lines.append(f'    {{ "{key}", NULL, 0 }},')
        lines.append("};")
    lines.append("static const struct rmx_region rmx_regions[] __initconst = {")
    for i, row in enumerate(regions):
        path = row["source_path"]
        fixed = changes.get(path)
        addr, size = (fixed["start"], fixed["bytes"]) if fixed else ("0", 0)
        short = path.removeprefix(FIXED_PATH)
        if short in seen or not short or "/" in short:
            raise ValueError("unexpected reserved-memory name")
        seen.add(short)
        if fixed and fixed != snapshot["allocated"][path]:
            raise ValueError(f"fixed address differs from probe for {path}")
        status = '"okay"' if row["status_encoding_normalized"] and phone else "NULL"
        lines.append(f'    {{ "{short}", rmx_props{i}, ARRAY_SIZE(rmx_props{i}), {addr}ULL, {size}ULL, {status} }},')
    lines.append("};")
    args.output.write_text("\n".join(lines) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
