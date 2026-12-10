#!/usr/bin/env python3
"""Build the static FunctionFS tester and execute it on QEMU virt."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "minimal-initramfs"))
from build import archive_entries, deterministic_gzip, inspect_elf, inspect_newc, make_newc


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    args.out.mkdir(parents=True)
    manifest = json.loads((args.kernel.parent / "build-manifest.json").read_bytes())
    if (not manifest.get("usb_gadget_lab") or
            sha(args.kernel.read_bytes()) != manifest["files"]["Image"]["sha256"]):
        raise ValueError("Image does not match the USB gadget lab manifest")
    symbols = (args.kernel.parent / "System.map").read_bytes()
    if sha(symbols) != manifest["files"]["System.map"]["sha256"]:
        raise ValueError("System.map does not match the lab build")
    probes = ["mtu3_probe", "mtk_tphy_probe"]
    for name in probes:
        if not re.search(rb"^[0-9a-f]+ [tT] " + name.encode() + rb"$", symbols, re.M):
            raise ValueError(f"Missing driver entry point {name}")
    init = args.out / "init"
    command = ["aarch64-linux-gnu-gcc", "-static", "-Os", "-Wall", "-Wextra", "-Werror",
               "-Wl,--build-id=none,-z,max-page-size=4096,-z,noexecstack",
               str(HERE / "init.c"), "-o", str(init)]
    subprocess.run(command, check=True)
    init_data = init.read_bytes()
    elf = inspect_elf(init_data)
    entries = archive_entries(init_data)
    archive = make_newc(entries)
    inspect_newc(archive, entries)
    initrd = args.out / "initramfs.cpio.gz"
    initrd.write_bytes(deterministic_gzip(archive))
    log = args.out / "console.log"
    command = ["qemu-system-aarch64", "-machine", "virt,gic-version=3", "-accel", "tcg",
               "-cpu", "max", "-smp", "2", "-m", "512", "-nodefaults", "-display", "none",
               "-monitor", "none", "-serial", "stdio", "-nic", "none", "-no-reboot",
               "-kernel", str(args.kernel), "-initrd", str(initrd), "-append",
               "console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init loglevel=7 panic=-1"]
    passed = False
    with log.open("wb") as output, subprocess.Popen(
            command, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT) as emulator:
        try:
            deadline = time.monotonic() + 50
            while time.monotonic() < deadline and emulator.poll() is None:
                lines = log.read_text(errors="replace")
                if re.search(r"rmx-usb: FAIL|Kernel panic|Oops:|BUG:", lines):
                    break
                if all(marker in lines for marker in
                       ("rmx-usb: enumerated-high-speed", "rmx-usb: functionfs-bulk-roundtrip-passed")):
                    passed = True
                    break
                time.sleep(0.25)
        finally:
            if emulator.poll() is None:
                emulator.terminate()
                try:
                    emulator.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    emulator.kill()
                    emulator.wait(timeout=5)
    report = {
        "passed": passed, "kernel_release": manifest["kernel_release"],
        "kernel_sha256": manifest["files"]["Image"]["sha256"],
        "console_sha256": sha(log.read_bytes()), "init": elf,
        "init_source_sha256": sha((HERE / "init.c").read_bytes()),
        "initramfs_sha256": sha(initrd.read_bytes()), "udc": "dummy_udc.0",
        "device_speed_mbit": 480 if passed else None, "phone_hardware_tested": False,
        "linked_unexercised_driver_probes": probes,
    }
    (args.out / "verification.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report))
    if not passed:
        print("\n".join(log.read_text(errors="replace").splitlines()[-40:]), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
