#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run MT6885 hardware adapters over in-process register banks. No hardware I/O."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
MT = HERE.parent / "mt6885"
PMICS = {
    "mt6359": "5ebbead248ec21e1f49cd6a1f773d9489177d4d07ac20fe484f8802e395ff61a",
    "mt6359p": "0a0ba4fbb922e700f54389fe246e95d97d50cd31c80c9c31ec4d51f1391655f3",
}


def section(path, first, last):
    data = path.read_text(encoding="utf-8")
    if data.count(first) != 1 or data.count(last) != 1 or data.index(first) >= data.index(last):
        raise ValueError(f"adapter test source drift in {path.name}: {first!r} to {last!r}")
    return data[data.index(first):data.index(last)]


def prepare(folder, include):
    # The host compiler must not pick up other Linux headers. These register
    # definitions must match the exact tree used to compile the phone kernel.
    for chip, digest in PMICS.items():
        name = Path("linux/mfd") / chip / "registers.h"
        header = (include / name).read_bytes()
        if sha256(header).hexdigest() != digest:
            raise ValueError(f"unrecognised {chip} register map")
        (folder / name).parent.mkdir(parents=True)
        (folder / name).write_bytes(header)
    (folder / "linux/iopoll.h").write_bytes(b"")  # bounded polling in test-board-adapter.c

    fixture = (HERE / "test-cold.c").read_text(encoding="utf-8")
    if fixture.count("int main(void)") != 1:
        raise ValueError("unexpected test fixture")
    # Use existing fake HCI, PHY, PMIC and clock models. Replace the simple
    # callbacks with those from mt6885-platform.h and the early collectors.
    usb = MT / "usb-power-readout.h"
    early = HERE / "host-readout.h"
    board = HERE / "ro-board.h"
    headers = {
        "cold-fixture.h": fixture.replace("int main(void)", "int cold_fixture_main(void)"),
        "real-power.h": section(HERE / "ro-core.h", "static bool rmx_power(void)", "static void rmx_settle(void)"),
        "early-board.h": (
            section(usb, "#define RMX_PMIF_INIT_DONE", "static bool rmx_usb_handoff_matches") +
            section(usb, "static int __init rmx_pmif_wait(", "static void __init rmx_pmic_readout(") +
            section(early, "struct rmx_hci_context {", "static struct rmx_hci_sample rmx_hci_boot") +
            section(early, "static bool __init rmx_hci_supply(", "static ssize_t rmx_ufs_host_show(") +
            section(HERE / "handoff-readout.h", "static bool __init rmx_ufs_clocks(",
                    "static ssize_t rmx_ufs_handoff_show(") +
            section(board, "static int __init rmx_ro_admit(", "late_initcall_sync(rmx_ro_admit)")
        ),
        "snapshot.h": section(MT / "usb-snapshot.h", "struct rmx_snapshot {", "static void __init rmx_log_snapshot("),
        "admission.h": (
            section(board, "static u32 rmx_port_path", "static void __init rmx_port_note") +
            section(board, "static void __init rmx_port_observe", "static struct kobj_attribute rmx_port_attr")
        ),
    }
    for name, text in headers.items():
        (folder / name).write_text(text, encoding="utf-8", newline="\n")


def run(folder, unit, cc, flags, *args):
    output = folder / ("test-" + unit + ".exe")
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                    *flags, "-I", str(folder), "-I", str(HERE),
                    str(HERE / f"test-{unit}-adapter.c"), "-o", str(output)], check=True)
    return subprocess.check_output([str(output), *args], timeout=60).replace(b"\r\n", b"\n")


def check_main(trace):
    lines = trace.splitlines()
    if len(lines) != 240 * 7 * 2:
        raise ValueError("incomplete source trace")
    unprogrammed = 0
    for i in range(0, len(lines), 2):
        step, label, *fields = lines[i].split()
        step2, label2, *board = lines[i+1].split()
        src = {k: int(v) for k, v in (item.split(b"=") for item in fields)}
        cold = {k: int(v) for k, v in (item.split(b"=") for item in board)}
        n = int(step)
        if n != (1, 2, 3, 4, 5, 6, 9)[(i//2) % 7] or step != step2 or label != b"RMXSRC1" or label2 != b"RMXCOLD1":
            raise ValueError("bad source sequence")
        if n == 1:
            if any(src.values()):
                raise ValueError("early source action")
            continue
        selected = 4 if n >= 3 or cold[b"boot_gates"] & 0x50000800 == 0x50000800 else 6
        mask = 15 if n == 9 else 11 if n >= 3 else 1
        if (src[b"selected"] != selected or cold[b"mux_on"] != selected or src[b"target"] != 4 or
                src[b"khz"] != 182000 or src[b"meter"] != mask or src[b"restored"] != mask or
                src[b"checked"] != cold[b"checkpoints"] or cold[b"line"] or cold[b"pll_start"]):
            raise ValueError("parent or meter error")
        if n == 9:
            unprogrammed += int(cold[b"pcw"] == 0 and cold[b"pll"] == 4)
    if unprogrammed != 112:
        raise ValueError("missing unprogrammed MSDCPLL coverage")
    return dict(mainpll_profiles=240, msdc_unprogrammed=unprogrammed, source_sha256=sha256(trace).hexdigest())


def check(board, port):
    lines = board.splitlines(keepends=True)
    prefix, failures = lines.pop().split()
    if prefix != b"survey-read-faults" or int(failures) != 137:
        raise ValueError("incomplete PMIF fault injection")
    if len(lines) != 240 * 7 or len(port.splitlines()) != 126:
        raise ValueError("incomplete board or USB run")
    profiles = set()
    for i in range(0, len(lines), 7):
        for expected, row in zip((1, 2, 3, 4, 5, 6, 9), lines[i:i + 7], strict=True):
            step, magic, *values = row.split()
            data = {k: int(v) for k, v in (word.split(b"=") for word in values)}
            if int(step) != expected or magic != b"RMXCOLD1" or data[b"line"] or data[b"rollback"]:
                raise ValueError("invalid board transition")
            if expected == 9:
                profile = tuple(data[k] for k in (b"boot_gates", b"boot_mux", b"boot_rails", b"pll_start"))
                profiles.add(profile)
                if (data[b"written"] != 22 or data[b"verified"] != 0x3fffff or data[b"final"] != 0x3fffff or
                        data[b"pm_write"] != (15 ^ data[b"boot_rails"]) or data[b"asserted"] != 0x8280 or
                        data[b"held"] != 0x8280 or data[b"released"] or data[b"checkpoints"] != 0x27f):
                    raise ValueError("incomplete board reset or PHY configuration")
    if len(profiles) != 240 or sum(p[-1] for p in profiles) != 112:
        raise ValueError("missing gated or unpowered cases")
    for n, row in enumerate(port.splitlines(), 2):
        start = f"RMXPORT1 path=2 samples={n} ready=1 " if n < 127 else "RMXPORT1 path=1 samples=0 ready=0 "
        if not row.startswith(start.encode("ascii")):
            raise ValueError("USB cable or active port handling changed")
    return dict(simulated=True, physical_io=False, profiles=len(profiles), states=len(lines),
                pmif_read_failures=int(failures), pll_off=112, delayed_cable_cases=125,
                board_sha256=sha256(b"".join(lines)).hexdigest(), port_sha256=sha256(port).hexdigest())


def check_bias(trace):
    lines = trace.splitlines(keepends=True)
    if lines.pop().strip() != b"selector-read-faults 191" or len(lines) != 240 * 7 * 3:
        raise ValueError("selector fault coverage")
    profiles = [0] * 8
    for i in range(0, len(lines), 3):
        step, marker, *fields = lines[i].split()
        data = {k: int(v) for k, v in (item.split(b"=") for item in fields)}
        if marker != b"RMXBIAS1" or lines[i+1].split()[0] != step or data[b"oc"]:
            raise ValueError("bias state")
        if step == b"1":
            if any(data.values()):
                raise ValueError("selector activity before survey")
            continue
        mask = data[b"missing"]
        order = 0
        for bit in (4, 2, 1):
            if mask & bit:
                order = order * 16 + bit
        if (data[b"park_khz"] != (26000 if int(step) >= 3 else 0) or
                data[b"park_raw"] != (256 if int(step) >= 3 else 0) or
                any(data[k] != mask for k in (b"program", b"confirmed", b"enabled", b"settled")) or
                data[b"order"] != order or data[b"pg_before"] != 15 ^ mask or data[b"pg_after"] != 15 or
                data[b"unlock"] != mask & 1 or data[b"relock"] != mask & 1 or data[b"owners"] != 7):
            raise ValueError("selector, enable or PG mismatch")
        if step == b"9":
            profiles[mask] += 1
    if profiles != [142] + [14] * 7:
        raise ValueError("missing selector profile")
    check_main(b"".join(line for i, line in enumerate(lines) if i % 3))
    return dict(selector_pmif_failures=191, selector_profiles=profiles, bias_sha256=sha256(trace).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ack-include", type=Path, required=True)
    parser.add_argument("--cc", action="append", choices=("gcc", "clang"))
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    builds = [(cc, ["-O2"]) for cc in (args.cc or ["gcc"])]
    if args.sanitize:
        builds.append(("clang", ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]))
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        prepare(folder, args.ack_include)
        results = []
        for cc, flags in builds:
            board = run(folder, "board", cc, flags)
            port = run(folder, "port", cc, flags)
            results.append(dict(**check(board, port),
                                **check_bias(run(folder, "board", cc, flags, "--selectors")),
                                **check_main(run(folder, "board", cc, flags, "--mainpll"))))
        if any(r != results[0] for r in results):
            raise ValueError("host adapter traces changed between compilers")
        print("RMX_ADAPTERS", json.dumps(dict(results[0], builds=len(builds)), sort_keys=True))


if __name__ == "__main__":
    main()
