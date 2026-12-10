#!/usr/bin/env python3
"""Run the production /init unchanged on the pinned virtual USB lab kernel."""
import gzip
import hashlib
import json
from pathlib import Path
import stat
import subprocess
import sys
import time
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "minimal-initramfs"))
from build import archive_entries, make_newc, inspect_newc


def main():
    kernel, out, host = map(Path, sys.argv[1:])
    digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
    manifest = json.loads(kernel.with_name("build-manifest.json").read_bytes())
    rev = (kernel.parents[2] / "revision").read_text().strip()
    config = kernel.with_name("final.config")
    if (manifest["build_definitions_commit"] != rev or not manifest["usb_gadget_lab"] or
            manifest["source_commit"] != "846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef" or
            manifest["files"]["Image"]["sha256"] != digest(kernel) or
            manifest["final_config_sha256"] != digest(config) or
            not {"CONFIG_FUTEX=y", "CONFIG_USB_DUMMY_HCD=y"}.issubset(config.read_text().splitlines())):
        raise ValueError("Unexpected dummy controller kernel")
    with TemporaryDirectory() as td:
        tmp = Path(td)
        key = tmp / "test.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-out", key,
                        "-pkeyopt", "rsa_keygen_bits:2048"], check=True, stderr=subprocess.DEVNULL)
        pub = subprocess.check_output(["openssl", "pkey", "-in", key, "-pubout"])
        entries = archive_entries((out / "init").read_bytes())
        entries.extend((d, stat.S_IFDIR | 0o755, b"", 0, 0) for d in ("bin", "config", "ffs"))
        entries.extend((name, stat.S_IFREG | mode, data, 0, 0) for name, mode, data in (
            ("host.pem", 0o400, pub), ("test-only.pem", 0o400, key.read_bytes()),
            ("launch", 0o700, host.read_bytes()), ("bin/busybox", 0o755, (out / "busybox").read_bytes())))
        entries.extend(("bin/" + cmd, stat.S_IFLNK | 0o777, b"busybox", 0, 0) for cmd in ("sh", "id", "uname"))
        archive = make_newc(entries)
        inspect_newc(archive, entries)
        rd = tmp / "test.gz"
        rd.write_bytes(gzip.compress(archive))
        log = tmp / "console"
        cmd = ["qemu-system-aarch64", "-machine", "virt,gic-version=3", "-accel", "tcg",
               "-cpu", "max", "-smp", "2", "-m", "512", "-nodefaults", "-display", "none",
               "-monitor", "none", "-serial", "stdio", "-nic", "none", "-no-reboot",
               "-kernel", str(kernel), "-initrd", str(rd), "-append",
               "console=ttyAMA0 rdinit=/launch loglevel=7 panic=-1 printk.devkmsg=on"]
        with log.open("wb") as stream, subprocess.Popen(cmd, stdout=stream, stderr=subprocess.STDOUT,
                                                         stdin=subprocess.DEVNULL) as proc:
            try:
                deadline = time.monotonic() + 90
                while time.monotonic() < deadline:
                    data = log.read_bytes()
                    if b"RMX_TEST_OK high-speed AUTH uid=2000 uname=6.18.33" in data:
                        break
                    if b"RMX_TEST_FAIL" in data or proc.poll() is not None:
                        raise RuntimeError("USB guest failed")
                    time.sleep(0.25)
                else:
                    raise TimeoutError("USB guest timed out")
            finally:
                proc.kill()
                proc.wait()
                lines = log.read_text(errors="replace").splitlines()
                print("\n".join(l for l in lines if "RMXDEV1:" not in l or l.endswith(":00."))[-3600:])
        result = dict(passed=True, dummy_udc_only=True, physical_usb_tested=False,
                      init_sha256=digest(out / "init"), lab_kernel_sha256=digest(kernel), lab_revision=rev,
                      high_speed=True, rsa_auth=True, shell_uid=2000, uname_checked=True)
        (out / "usb-test.json").write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    main()
