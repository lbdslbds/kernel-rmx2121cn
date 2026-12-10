#!/usr/bin/env python3
"""Execute the tiny init on QEMU virt; never use the RMX2121 device tree."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import socket
import struct
import subprocess
from tempfile import TemporaryDirectory
import time

IMAGE_SHA256 = "f6c881edb063bd55d4ae7319a62a05b9c4f5b7960e5fe30bb5bc0a4d50e7373e"
MARKERS = ["stage=entered", "pid=1", "mount-proc=0", "mount-sysfs=0",
           "mount-devtmpfs=-19", "devtmpfs=fallback-to-archive-character-nodes",
           "uname=0", "machine=aarch64", "stage=idle; persistent-storage=untouched-by-init"]


def read_slot(raw):
    """Apply the OEM 4.14 DBGC header checks and concatenate the ring in read order."""
    sig, start, size = struct.unpack_from("<III", raw)
    if len(raw) != 0x40000 or sig != 0x43474244 or not 0 <= start <= size <= len(raw) - 12 or not size:
        raise ValueError("Invalid or empty OEM console slot")
    return raw[12 + start:12 + size] + raw[12:12 + start]


def verify_slots(endpoint, out, release):
    # Freeze the guest while taking a single physical snapshot of both slots.
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(15)
        sock.connect(str(endpoint))
        with sock.makefile("rwb") as qmp:
            if "QMP" not in json.loads(qmp.readline()):
                raise ValueError("Missing QMP greeting")

            def execute(command, **args):
                qmp.write(json.dumps({"execute": command, "arguments": args}).encode() + b"\n")
                qmp.flush()
                while True:
                    reply = json.loads(qmp.readline())
                    if "event" not in reply:
                        if "return" not in reply:
                            raise ValueError(f"{command}: {reply}")
                        return

            execute("qmp_capabilities")
            execute("stop")
            dump = out / "qemu-oem-consoles.bin"
            execute("pmemsave", val=0x4d05f000, size=0x80000, filename=str(dump.resolve()))
    data = dump.read_bytes()
    primary = read_slot(data[:0x40000])
    backup = read_slot(data[0x40000:])
    if primary != backup or any(marker not in backup for marker in (
            b"RMX618_MIRROR: two OEM console slots enabled", b"rmx618-init: pid=1",
            b"rmx618-init: release=" + release.encode(), b"rmx618-init: stage=idle")):
        raise ValueError("OEM console copies differ or lack diagnostic markers")
    return {"identical": True, "bytes_per_log": len(backup),
            "log_sha256": hashlib.sha256(backup).hexdigest(),
            "snapshot_sha256": hashlib.sha256(data).hexdigest(),
            "physical_reset_retention_tested": False}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--initrd", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--expected-kernel-sha256", default=IMAGE_SHA256,
                        help="Required image digest from the reviewed build provenance")
    parser.add_argument("--expected-release", default="6.18.33-android17-5-maybe-dirty-4k")
    parser.add_argument("--virt-dtb", type=Path, help="Synthetic QEMU virt device tree")
    parser.add_argument("--memory-mib", type=int, default=1024)
    parser.add_argument("--check-oem-consoles", action="store_true")
    parser.add_argument("--require-kmsg-markers", action="store_true",
                        help="Require timestamped kernel log markers in addition to console output")
    options = parser.parse_args()
    options.out.mkdir(parents=True, exist_ok=True)
    report = {"passed": False, "platform": "QEMU virt only", "phone_boot_tested": False,
              "rmx2121_dtb_used": False, "storage_devices_attached": False,
              "network_devices_attached": False}
    process = None
    qmp_dir = TemporaryDirectory(prefix="rmx-qmp-") if options.check_oem_consoles else None
    log_path = options.out / "console.log"
    try:
        if options.memory_mib <= 0:
            raise ValueError("QEMU memory size must be positive")
        report["memory_mib"] = options.memory_mib
        if not re.fullmatch(r"[a-f0-9]{64}", options.expected_kernel_sha256):
            raise ValueError("invalid expected Image SHA-256")
        if not re.fullmatch(r"[A-Za-z0-9._+\-]{1,160}", options.expected_release):
            raise ValueError("invalid expected kernel release")
        report["expected_kernel_sha256"] = options.expected_kernel_sha256
        report["expected_release"] = options.expected_release
        report["kernel_sha256"] = hashlib.sha256(options.kernel.read_bytes()).hexdigest()
        if report["kernel_sha256"] != options.expected_kernel_sha256:
            raise ValueError("kernel does not match the expected Image digest")
        report["initramfs_sha256"] = hashlib.sha256(options.initrd.read_bytes()).hexdigest()
        report["qemu_version"] = subprocess.check_output(
            ["qemu-system-aarch64", "--version"], text=True).strip()
        command = ["qemu-system-aarch64", "-machine", "virt,gic-version=3", "-accel", "tcg",
                   "-cpu", "max", "-smp", "2", "-m", str(options.memory_mib), "-nodefaults",
                   "-display", "none", "-monitor", "none", "-serial", "stdio",
                   "-nic", "none", "-no-reboot", "-kernel", str(options.kernel.resolve()),
                   "-initrd", str(options.initrd.resolve()), "-append",
                   "console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init loglevel=7 panic=-1"]
        if options.virt_dtb:
            report["synthetic_virt_dtb_sha256"] = hashlib.sha256(options.virt_dtb.read_bytes()).hexdigest()
            command.extend(("-dtb", str(options.virt_dtb.resolve())))
        if qmp_dir:
            endpoint = Path(qmp_dir.name) / "monitor"
            command.extend(("-qmp", f"unix:{endpoint},server=on,wait=off"))
        report["command"] = command
        report["required_timestamped_kmsg_markers"] = options.require_kmsg_markers
        prefix = r"\[\s*\d+\.\d+\] " if options.require_kmsg_markers else ""
        expected_lines = [re.compile(prefix + re.escape("rmx618-init: " + marker) + r"(?:\r?\n)")
                          for marker in (*MARKERS, "release=" + options.expected_release)]
        start = time.monotonic()
        found_at = None
        with log_path.open("wb") as log:
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
            while time.monotonic() - start < 180:
                text = log_path.read_text(errors="replace")
                markers = all(pattern.search(text) for pattern in expected_lines)
                if re.search(r"Kernel panic|Oops:|BUG:|Unable to handle kernel", text):
                    raise ValueError("kernel fault in console log")
                if process.poll() is not None:
                    raise ValueError("QEMU exited before observation completed")
                if markers and found_at is None:
                    found_at = time.monotonic()
                if found_at is not None and time.monotonic() - found_at >= 5:
                    if qmp_dir:
                        report["oem_consoles"] = verify_slots(endpoint, options.out, options.expected_release)
                    report["passed"] = True
                    break
                time.sleep(0.5)
        report["elapsed_seconds"] = round(time.monotonic() - start, 2)
        report["required_markers"] = MARKERS
        report["idle_observation_seconds"] = 5 if report["passed"] else 0
        if not report["passed"]:
            raise ValueError("diagnostic init did not reach the expected state within 180 seconds")
    except Exception as error:
        report["passed"] = False
        report["error"] = f"{type(error).__name__}: {error}"
    finally:
        if process is not None and process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        report["qemu_exit_code_after_host_stop"] = process.returncode if process else None
        if qmp_dir:
            qmp_dir.cleanup()
        if log_path.exists():
            final_text = log_path.read_text(errors="replace")
            if re.search(r"Kernel panic|Oops:|BUG:|Unable to handle kernel", final_text):
                report["passed"] = False
                report["error"] = "kernel fault in final console log"
            report["console_sha256"] = hashlib.sha256(log_path.read_bytes()).hexdigest()
        (options.out / "verification.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({"passed": report["passed"], "error": report.get("error")}))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
