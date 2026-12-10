#!/usr/bin/env python3
"""Reproduce the observed OEM reservations and derive a QEMU-only fixed layout."""
import argparse
from dataclasses import dataclass
from hashlib import sha256
import json
from pathlib import Path
import re
import struct

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
PAGE = 4096
ZMC = "/reserved-memory/zone-movable-cma-memory"
WINDOW_NODES = {"/reserved-memory/reserve-memory-sspm_share",
                "/reserved-memory/reserve-memory-mcupm_share"}


@dataclass(frozen=True, order=True)
class Span:
    start: int
    end: int

    def __post_init__(self):
        if not 0 <= self.start < self.end <= 1 << 64:
            raise ValueError(f"invalid physical range: {self}")

    @property
    def size(self):
        return self.end - self.start

    def overlap(self, other):
        return self.start < other.end and other.start < self.end

    def contains(self, other):
        return self.start <= other.start and other.end <= self.end

    def as_json(self):
        return {"start": hex(self.start), "end_exclusive": hex(self.end), "bytes": self.size}


@dataclass(frozen=True)
class Request:
    path: str
    compatible: tuple
    no_map: bool
    span: Span | None
    size: int = 0
    alignment: int = 0
    windows: tuple = ()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def load(path):
    return json.loads(path.read_bytes())


def as_number(value):
    return int(value, 0) if isinstance(value, str) else value


def range_pair(pair):
    return Span(*map(as_number, pair))


def recorded_range(row):
    return range_pair((row["start"], row["end_exclusive"]))


def numbers(cells, width):
    if len(cells) % width:
        raise ValueError("unexpected DT cell count")
    return (sum(int(value, 16) << (32 * (width - 1 - i))
                for i, value in enumerate(cells[pos:pos + width]))
            for pos in range(0, len(cells), width))


def requests(mapping):
    result = []
    for row in mapping:
        props = row["source_hardware_properties"]
        if props.get("status", ["okay"])[0] not in ("ok", "okay"):
            continue
        if "reg" in props:
            base, size = numbers(props["reg"], 2)
            result.append(Request(row["source_path"], tuple(props.get("compatible", [])),
                                  props.get("no-map", False), Span(base, base + size)))
            continue
        size, = numbers(props["size"], 2)
        align, = numbers(props["alignment"], 2)
        values = list(numbers(props["alloc-ranges"], 2))
        require(len(values) > 0 and len(values) % 2 == 0 and size > 0
                and align > 0 and align & (align - 1) == 0,
                f"unsupported dynamic request: {row['source_path']}")
        windows = tuple(Span(start, start + length) for start, length in zip(values[::2], values[1::2]))
        result.append(Request(row["source_path"], tuple(props.get("compatible", [])),
                              props.get("no-map", False), None, size, align, windows))
    return result


def of414_order(requested):
    """Linux 4.14 lib/sort.c heap order for equal base=0 dynamic entries."""
    values = list(requested)

    def base(i):
        return values[i].span.start if values[i].span else 0

    def sift(n, root):
        while 2 * root + 1 < n:
            child = 2 * root + 1
            if child + 1 < n and base(child) < base(child + 1):
                child += 1
            if base(root) >= base(child):
                break
            values[root], values[child] = values[child], values[root]
            root = child

    for i in range(len(values) // 2 - 1, -1, -1):
        sift(len(values), i)
    for i in range(len(values) - 1, 0, -1):
        values[0], values[i] = values[i], values[0]
        sift(i, 0)
    return [item for item in values if item.span is None]


def available(ram, window, excluded):
    cursor, end = max(ram.start, window.start, PAGE), min(ram.end, window.end)
    for blocked in sorted(excluded):
        if cursor >= end or blocked.start >= end:
            break
        if blocked.end <= cursor:
            continue
        if blocked.start > cursor:
            yield Span(cursor, blocked.start)
        cursor = blocked.end
    if cursor < end:
        yield Span(cursor, end)


def slot(free, size, align, bottom_up):
    if bottom_up:
        base = (free.start + align - 1) // align * align
    else:
        base = (free.end - size) // align * align
    if free.start <= base and base + size <= free.end:
        return Span(base, base + size)
    return None


def allocate(ram, item, excluded, recorded=()):
    """Top-down for 4.14; in ACK the earlier OF regions can select a direction."""
    for window in item.windows:
        from_start = any(s.start <= window.start <= s.end for s in recorded)
        from_end = any(s.start <= window.end <= s.end for s in recorded)
        bottom_up = from_start and not from_end
        free = [span for memory in ram for span in available(memory, window, excluded)]
        for span in free if bottom_up else reversed(free):
            found = slot(span, item.size, item.alignment, bottom_up)
            if found:
                return found, bottom_up
    raise ValueError(f"no aligned room for {item.path}")


def replay(ram, fixed, order, extra, mode, zmc_cma_bytes=0):
    excluded = [item.span for item in fixed] + extra
    recorded = []
    result = {}
    for item in order:
        selected, bottom_up = allocate(ram, item, excluded, recorded if mode == "ack" else ())
        reserved = selected
        if item.path == ZMC and mode == "oem":
            require(selected.size > zmc_cma_bytes > 0, "invalid ZMC split")
            reserved = Span(selected.end - zmc_cma_bytes, selected.end)
        result[item.path] = {"selected": selected, "retained": reserved, "no_map": item.no_map,
                             "direction": "bottom-up" if bottom_up else "top-down"}
        recorded.append(selected)
        excluded.append(reserved)
    return result


def printable(result):
    return {path: {key: value.as_json() if isinstance(value, Span) else value
                   for key, value in info.items()} for path, info in result.items()}


def image_placement(image):
    blob = image.read_bytes()
    require(len(blob) >= 64 and blob[56:60] == b"ARMd", "not an ARM64 Image")
    text_offset, size, flags = struct.unpack_from("<QQQ", blob, 8)
    require(size >= len(blob) and flags & 7 == 2, "unexpected ARM64 Image size, byte order or page size")
    return text_offset, size, flags, sha256(blob).hexdigest()


def validate_capture(path):
    """Read only fixed-format records emitted by the dedicated 4.14 build."""
    snapshots, dynamic, fdt = {}, {}, None
    active = None
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if "RMX414_OF " not in line:
            continue
        record = line.split("RMX414_OF ", 1)[1]
        if match := re.fullmatch(r"fdt (0x[0-9a-f]+) (\d+)", record):
            require(fdt is None and not snapshots, "duplicate or late FDT record")
            address, size = int(match[1], 16), int(match[2])
            require(address % 8 == 0 and 0 < size <= 2 << 20, "invalid recorded FDT placement")
            fdt = Span(address, address + size)
        elif match := re.fullmatch(r"begin (before|after) (\d+) (\d+) ([01]) (0x[0-9a-f]+)", record):
            phase = match[1]
            require(active is None and phase not in snapshots and fdt is not None, "bad snapshot start")
            require((phase == "before") == (not snapshots), "snapshot phase order differs")
            active = {"phase": phase, "count_m": int(match[2]), "count_r": int(match[3]),
                      "bottom_up": bool(int(match[4])), "current_limit": match[5], "M": [], "R": []}
        elif match := re.fullmatch(r"range ([MR]) (\d+) (0x[0-9a-f]+) (0x[0-9a-f]+) (0x[0-9a-f]+) (-?\d+)", record):
            require(active is not None, "range outside a snapshot")
            table = active[match[1]]
            require(int(match[2]) == len(table), "snapshot indices are incomplete")
            base, size = int(match[3], 16), int(match[4], 16)
            span = Span(base, base + size)
            if table:
                require(recorded_range(table[-1]).end <= span.start, "snapshot ranges overlap or are out of order")
            table.append({**span.as_json(), "flags": match[5], "nid": int(match[6])})
        elif match := re.fullmatch(r"end (before|after)", record):
            require(active is not None and active["phase"] == match[1]
                    and len(active["M"]) == active["count_m"] and len(active["R"]) == active["count_r"],
                    "incomplete snapshot")
            snapshots[match[1]], active = active, None
        elif match := re.fullmatch(r"dynamic ([a-zA-Z0-9,_@.+-]+) 0 (0x[0-9a-f]+) (0x[0-9a-f]+)", record):
            name = "/reserved-memory/" + match[1]
            require(list(snapshots) == ["before"] and active is None and name not in dynamic,
                    "invalid dynamic allocation order")
            start, size = int(match[2], 16), int(match[3], 16)
            dynamic[name] = Span(start, start + size)
        else:
            raise ValueError("unrecognized or failed RMX414_OF record")
    require(list(snapshots) == ["before", "after"] and active is None and fdt is not None,
            "missing pre/post reserved-memory snapshot")
    require(any(recorded_range(row).contains(fdt) for row in snapshots["before"]["R"]),
            "recorded FDT extent is not in the pre-allocation reserved table")
    return fdt, snapshots, dynamic


def collect_probe(path, ram, old, target_bases, predicted, expected_cma):
    fdt, snapshots, actual = validate_capture(path)
    require(list(actual) == [item.path for item in old], "probe allocation sequence differs from OEM")
    for item in old:
        selected = actual[item.path]
        require(selected.size == item.size and selected.start % item.alignment == 0
                and any(window.contains(selected) for window in item.windows)
                and ram.contains(selected), f"invalid probe range for {item.path}")
    before, after = snapshots["before"], snapshots["after"]
    evidence = {"fdt": fdt.as_json(), "snapshots": snapshots,
                "allocated": {key: span.as_json() for key, span in actual.items()},
                "changed_from_previous_measured_bases": [key for key in target_bases
                                                        if actual[key].start != target_bases[key]],
                "changed_from_header_assumption_model": [key for key in actual
                                                       if actual[key] != predicted[key]["selected"]]}
    # The 4.14 model implemented here covers the observed non-NUMA, neutral
    # top-down scenario. Preserve the measurement if it falls outside it.
    if before["bottom_up"] or any(as_number(row["flags"]) not in (0, 4) for row in before["M"]):
        evidence["replayed_from_measured_memblock"] = False
        evidence["reason"] = "observed memblock flags or direction outside the model"
        return evidence
    memory = [recorded_range(row) for row in before["M"] if not as_number(row["flags"]) & 4]
    reserved = [recorded_range(row) for row in before["R"]]
    final_memory = [recorded_range(row) for row in after["M"] if not as_number(row["flags"]) & 4]
    final_reserved = [recorded_range(row) for row in after["R"]]
    zmc = actual[ZMC]
    split = Span(zmc.end - expected_cma.size, zmc.end)
    prefix = Span(zmc.start, split.start)
    evidence["zmc_cma_suffix_present_in_final_reserved_table"] = any(
        row.contains(split) for row in final_reserved)
    evidence["zmc_released_prefix_present_and_not_reserved"] = (
        any(row.contains(prefix) for row in final_memory)
        and not any(row.overlap(prefix) for row in final_reserved))
    try:
        measured = replay(memory, [], old, reserved, "oem", expected_cma.size)
    except ValueError as error:
        evidence["replayed_from_measured_memblock"] = False
        evidence["reason"] = str(error)
        return evidence
    evidence["replayed_from_measured_memblock"] = True
    evidence["changed_from_measured_memblock_model"] = [key for key in actual
                                                       if actual[key] != measured[key]["selected"]]
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    placement = parser.add_mutually_exclusive_group(required=True)
    placement.add_argument("--image", type=Path)
    placement.add_argument("--reservations-only", action="store_true",
                           help="Replay reservations without modeling a particular ACK Image")
    parser.add_argument("--probe-log", type=Path)
    parser.add_argument("--require-probe-match", action="store_true",
                        help="Require direct probe input, a successful replay, and the same addresses")
    args = parser.parse_args()
    evidence = load(HERE / "evidence-map.json")
    observed = load(ROOT / "reports/reserved-memory-contract-20261031.json")
    inputs = load(HERE / "memblock-scenarios.json")
    ram = range_pair(inputs["ram"])
    all_req = requests(evidence["reserved_memory_mapping"])
    fixed = [item for item in all_req if item.span is not None]
    dynamic = [item for item in all_req if item.span is None]
    old = of414_order(all_req)
    require((len(fixed), len(dynamic)) == (30, 12), "DT request inventory differs")
    for label, order in (("old414_order", old), ("ack618_order", dynamic)):
        require([item.path for item in order] == observed["allocation_order_replay"][label],
                f"dynamic order differs: {label}")
    require(all(ram.contains(item.span) for item in fixed)
            and not any(left.span.overlap(right.span) for i, left in enumerate(fixed)
                        for right in fixed[i + 1:]), "overlapping or out-of-RAM fixed regions")
    target_bases = {row["node"]: as_number(row["actual_base"]) for row in observed["dynamic_regions"]
                    if row["actual_base"] is not None}
    expected_zmc = recorded_range(observed["zmc_contract_change"]["old414_cma_subregion"])
    unknown_union = recorded_range(observed["unassigned_no_map_union"])
    require(len(target_bases) == 8, "missing measured kernel addresses")

    scenarios = {}
    old_layouts = {}
    for name, scenario in inputs["scenarios"].items():
        image, initrd = range_pair(scenario["image"]), range_pair(scenario["initrd"])
        fdt_start = as_number(scenario["boot_header_dtb_address"])
        stated_fdt = Span(fdt_start, fdt_start + scenario["fdt_size_bytes"])
        given = replay([ram], fixed, old, [image, initrd, stated_fdt], "oem", expected_zmc.size)
        control = replay([ram], fixed, old, [image, initrd], "oem", expected_zmc.size)
        require(given == control, f"boot header FDT address affected modeled result: {name}")
        require(all(given[key]["selected"].start == base for key, base in target_bases.items())
                and given[ZMC]["retained"] == expected_zmc, f"old observation mismatch: {name}")
        pair = sorted(given[key]["selected"] for key in WINDOW_NODES)
        require(pair[0].end == pair[1].start and Span(pair[0].start, pair[1].end) == unknown_union,
                f"old SSPM/MCUPM aggregate differs: {name}")
        scenarios[name] = {"fdt_sha256": scenario["fdt_sha256"],
                           "header_fdt_assumption": stated_fdt.as_json(),
                           "identical_if_header_fdt_reservation_omitted": True,
                           "observed_bases_reproduced": len(target_bases),
                           "allocations": printable(given)}
        old_layouts[name] = given

    representative = old_layouts["normal_compiled_run5_414"]
    probe = (collect_probe(args.probe_log, ram, old, target_bases, representative, expected_zmc)
             if args.probe_log else None)
    if args.require_probe_match:
        require(probe is not None and probe["replayed_from_measured_memblock"]
                and not probe["changed_from_measured_memblock_model"]
                and not probe["changed_from_previous_measured_bases"]
                and probe["zmc_cma_suffix_present_in_final_reserved_table"]
                and probe["zmc_released_prefix_present_and_not_reserved"],
                "the captured OEM memory contract didn't reproduce")

    for layout in old_layouts.values():
        require(layout == representative, "OEM layout varies across modeled inputs")

    # First fixed experiment keeps the entire ZMC request. Releasing its prefix
    # requires a separate review of its firmware and old CMA use.
    candidate = ({key: recorded_range(row) for key, row in probe["allocated"].items()}
                 if args.require_probe_match else
                 {key: row["selected"] for key, row in representative.items()})
    require(not any(value.overlap(item.span) for value in candidate.values() for item in fixed)
            and not any(left.overlap(right) for i, left in enumerate(candidate.values())
                        for right in list(candidate.values())[i + 1:]),
            "fixed-window candidate overlaps another reservation")
    report = {
        "schema_version": 1, "passed": True, "mode": "source-based replay and QEMU fixture planning",
        "ram": ram.as_json(), "ack_source": observed["ack_commit"], "oem_source": observed["old414_commit"],
        "fixed_dt_regions": len(fixed), "dynamic_dt_requests": len(dynamic),
        "historic_measured_bases": target_bases, "oem_scenarios": scenarios,
        "oem_measured_preallocation_state": probe,
        "qemu_fixed_window_candidate": {key: value.as_json() for key, value in candidate.items()},
        "candidate_zmc_kept_full": True, "candidate_zmc_bytes": candidate[ZMC].size,
        "candidate_zmc_prefix_reclaimed": False,
        "candidate_uses_direct_probe": args.require_probe_match,
        "unmeasured_model_only_bases": ([] if args.require_probe_match else
                                       sorted(set(candidate) - set(target_bases))),
        "scope": [
            "OEM replay uses neutral flags, top-down allocation, recorded Image/initrd extents and an optional DT header placement assumption. Other early firmware/allocator state must be confirmed by the probe.",
            "Replay encodes the observed 576 MiB ZMC CMA suffix as a source-backed callback effect. This does not independently choose or validate that size.",
            "The ACK prediction omits unknown LK/initrd/FDT and early state. The separate QEMU run tests a synthetic tree and does not establish phone placement.",
            "The fixture uses the twelve 4.14 probe bases only when --require-probe-match is supplied and passes. The QEMU fixture does not establish firmware ownership or certify a phone layout."
        ],
    }
    summary = {"oem_observed_matches_per_scenario": len(target_bases), "scenarios": len(scenarios),
               "model_only_bases": len(report["unmeasured_model_only_bases"])}
    if args.image:
        offset, size, flags, image_hash = image_placement(args.image)
        nominal_oem_address = range_pair(inputs["scenarios"]["normal_compiled_run5_414"]["image"]).start
        header_compatible = nominal_oem_address >= offset and (nominal_oem_address - offset) % (2 << 20) == 0
        ack_start = ram.start + offset
        ack_image = Span(ack_start, ack_start + size)
        ack_simulation = replay([ram], fixed, dynamic, [ack_image], "ack")
        # Keep the original field order because the model is also an artifact input.
        keys = list(report)
        position = keys.index("qemu_fixed_window_candidate")
        result = {
            "with_ack_allocation_order_no_firmware": printable(ack_simulation),
            "changed_model_bases": [key for key in candidate if candidate[key] != ack_simulation[key]["selected"]],
            "kernel_image_placement": {"sha256": image_hash, "text_offset": hex(offset), "effective_size": size,
                                       "flags": hex(flags), "oem_header_kernel_addr": hex(nominal_oem_address),
                                       "oem_header_addr_satisfies_ack_alignment_if_used_verbatim": header_compatible,
                                       "ack_aligned_model_image": ack_image.as_json(),
                                       "lk_actual_placement_for_ack_observed": False},
        }
        report = {**{key: report[key] for key in keys[:position]}, **result,
                  **{key: report[key] for key in keys[position:]}}
        summary["ack_changed_model_bases"] = len(report["changed_model_bases"])
        summary["old_header_addr_compatible_with_ack"] = header_compatible
    else:
        report["mode"] = "source-based replay of measured fixed reservations"
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary))


if __name__ == "__main__":
    main()
