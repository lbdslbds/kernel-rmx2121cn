#!/usr/bin/env python3
"""Boot the isolated lab kernel on disposable QEMU UFS media and dummy USB."""
import argparse
import gzip
import json
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
import time

from fixture import CASES, DENSE_CASE, FORCE_GPT, LP_CASE, LP_INDEX, digest, expected_text, prepare
from lp_fixture import make_super, marker
from trace_check import verify_trace, verify_guard

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "minimal-initramfs"))
from build import archive_entries, make_newc, inspect_newc

RELEASE = "6.18.33-rmx2121-ufs-lab"
ACK = "846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef"
OK = b"RMX_TEST_OK high-speed AUTH uid=2000 uname=6.18.33"


def kernel_check(directory, revision):
    manifest = json.loads((directory / "build-manifest.json").read_bytes())
    image = (directory / "Image").read_bytes()
    config = (directory / "final.config").read_bytes()
    required = ("USB_DUMMY_HCD", "USB_CONFIGFS_F_FS", "SCSI_UFSHCD_PCI", "PCI_HOST_GENERIC",
                "SCSI_UFS_MEDIATEK", "PHY_MTK_UFS", "BLK_DEV_SD", "EFI_PARTITION")
    policy = manifest["ufs_submission_policy"]
    if (not re.fullmatch("[0-9a-f]{40}", revision) or manifest["build_definitions_commit"] != revision
            or not policy["qemu_only"] or policy["path"] != "drivers/ufs/core/ufshcd.c"
            or policy["policy_sha256"] != digest(Path(__file__).with_name("media-policy.h").read_text().encode())
            or b"RMX_UFS_GUARD query-denied" not in image
            or not manifest["usb_gadget_lab"] or not manifest["ufs_lab"] or not manifest["not_for_flashing"]
            or manifest["phone_boot_tested"] or manifest["physical_ufs_tested"] or "measured_fdt_layout" in manifest
            or manifest["source_commit"] != ACK or manifest["kernel_release"] != RELEASE
            or manifest["files"]["Image"]["sha256"] != digest(image) or image[56:60] != b"ARMd"
            or b"Linux version " + RELEASE.encode() + b" " not in image
            or manifest["final_config_sha256"] != digest(config)
            or not all(f"CONFIG_{n}=y" in config.decode().splitlines() for n in required)):
        raise ValueError("unexpected UFS/USB lab kernel")
    return digest(image)


def ramdisk(tmp, tools, units, lp_expected=None):
    # Generated only in a disposable runner directory. Never archive the keys or initramfs.
    key = tmp / "test-only.pem"
    subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-out", key,
                    "-pkeyopt", "rsa_keygen_bits:2048"], check=True, stderr=subprocess.DEVNULL)
    pub = subprocess.check_output(["openssl", "pkey", "-in", key, "-pubout"])
    entries = archive_entries((tools / "init").read_bytes())
    entries.extend((name, stat.S_IFDIR | 0o755, b"", 0, 0) for name in ("bin", "config", "ffs"))
    entries.extend((name, stat.S_IFREG | mode, blob, 0, 0) for name, mode, blob in (
        ("host.pem", 0o400, pub), ("test-only.pem", 0o400, key.read_bytes()),
        ("expected", 0o400, expected_text(units)), ("launch", 0o700, (tools / "host").read_bytes()),
        ("bin/busybox", 0o755, (tools / "busybox").read_bytes())))
    if lp_expected:
        entries.append(("lp-expected", stat.S_IFREG | 0o400, lp_expected, 0, 0))
    entries.extend(("bin/" + app, stat.S_IFLNK | 0o777, b"busybox", 0, 0)
                   for app in ("sh", "id", "uname", "cat", "sha256sum"))
    archive = make_newc(entries)
    inspect_newc(archive, entries)
    name = tmp / "guest.gz"
    name.write_bytes(gzip.compress(archive, compresslevel=3))
    return name


def guest_check(log, units):
    if "RMX_TEST_FAIL" in log or OK.decode() not in log or any(token in log for token in (
            "Kernel panic", "BUG:", "Oops:", "WARNING: CPU:", "I/O error, dev", "Call trace:")):
        raise ValueError("guest failure, kernel warning or incomplete transport")
    disks = re.findall(r"^RMX_UFS_DISK (sd[abc]) lun=([012]) parts=([012]|64)$", log, re.M)
    names = {"sd" + c for c in "abc"[:len(units)]}
    if (len(disks) != len(units) or {d[0] for d in disks} != names or
            {int(d[1]) for d in disks} != set(range(len(units)))):
        raise ValueError("missing or duplicate UFS LUN")
    wanted = {}
    for dev, lun, parts in disks:
        info = units[int(lun)]
        if len(info["partitions"]) != int(parts):
            raise ValueError("unexpected GPT recovery")
        wanted[dev] = info["sha256"]
        for p in info["partitions"]:
            if type(p["number"]) is not int or not 1 <= p["number"] <= 128:
                raise ValueError("invalid GPT index")
            node = dev + str(p["number"])
            if node in wanted:
                raise ValueError("duplicate GPT index")
            wanted[node] = p["sha256"]
    hashes = re.findall(r"^RMX_UFS_HASH (sd[abc][0-9]*) ([a-f0-9]{64})$", log, re.M)
    if len(hashes) != len(wanted) or dict(hashes) != wanted or f"RMX_UFS_OK devices={len(wanted)} ro=1\n" not in log:
        raise ValueError("missing read-only evidence or mismatched content")
    reply = "RMX_UFS_ADB_BEGIN\n2000\n" + RELEASE + "\n"
    reply += "".join(name + ":ro:denied\n" for name in sorted(wanted)) + "UFS_DONE\n"
    if log.count(reply) != 1:
        raise ValueError("ADB inventory or UID 2000 access check failed")
    return dict(lun_by_disk={d[0]: int(d[1]) for d in disks}, verified_devices=sorted(wanted),
                kernel_read_only=True, writable_opens_denied=True, shell_raw_reads_denied=True,
                shell_uid=2000, high_speed_dummy_usb=True, authenticated=True)


def verify_aliases(log, unit, disk):
    labels = {p["name"]:disk + str(p["number"]) for p in unit["partitions"]}
    pairs = {f"opporeserve{i}":f"oplusreserve{i}" for i in range(1, 7)}
    pairs["oppo_custom"] = "oplus_custom"
    required = [(old, new, labels[old]) for old, new in pairs.items()]
    actual = re.findall(r"^RMX_ALIAS (\S+) (\S+) (\S+)$", log, re.M)
    if (len(labels) != 64 or sorted(required) != sorted(actual) or
            log.count("RMX_NAMES_OK raw=64 aliases=7 rejected=3 exact=1\n") != 1):
        raise ValueError("incomplete or incorrect by-name alias proof")
    names = sorted([*labels, *pairs.values()])
    expected = "LP_DONE\n" + "".join(name + ":denied\n" for name in names) + "NAMES_DONE\n"
    if log.count(expected) != 1:
        raise ValueError("missing ADB by-name proof")
    return dict(raw_labels=len(labels), aliases=len(pairs), denied_paths=len(names), exact_only=True,
                duplicate_collision_and_invalid_rejected=True, gpt_unchanged=True)


def verify_streams(console, lp):
    rows = re.findall(r"^RMX_LP_STREAM (\w+) bytes=(\d+) packets=(\d+) sha256=([0-9a-f]{64})$", console, re.M)
    if len(rows) != 2 or console.count("RMX_LP_STREAM ") != 2:
        raise ValueError("missing binary transport evidence")
    streams = []
    for (name, count, packets, value), volume in zip(rows, lp["volumes"], strict=True):
        if name != volume["name"]:
            raise ValueError("unexpected stream ordering")
        expected = marker(name)
        if (int(count) != len(expected) or not 0 < int(packets) <= len(expected) <= 4095*int(packets)
                or value != volume["file_sha256"] or value != digest(expected)):
            raise ValueError("binary ADB file stream mismatch")
        streams.append(dict(name=name, bytes=int(count), packets=int(packets), sha256=value))
    return streams


def trace_evidence(text, console):
    # Keep only synthetic controller events for independent offline recounts.
    events = [line[line.index("ufs_exec_"):] for line in text.splitlines()
              if "ufs_exec_scsi_cmd" in line or "ufs_exec_query_cmd" in line]
    guard = [line[line.index("RMX_UFS_GUARD "):] for line in console.splitlines() if "RMX_UFS_GUARD " in line]
    return dict(controller=events, guard=guard)


def run_case(case, kernel, tools, thread="multi"):
    print(f"=== {case} / TCG {thread} ===", flush=True)
    with tempfile.TemporaryDirectory(prefix="ufs-lab-") as tmp_name:
        tmp = Path(tmp_name)
        media = tmp / "media"
        helper = tools / "shared-ext4" if case in LP_INDEX and case != LP_CASE else None
        payload, lp_expected, lp = make_super(tmp, helper) if case in LP_INDEX else (None, None, None)
        units = prepare(media, case, payload)
        rd = ramdisk(tmp, tools, units, lp_expected)
        trace = tmp / "trace"
        events = tmp / "events"
        events.write_text("ufs_exec_scsi_cmd\nufs_exec_query_cmd\n")
        log = tmp / "console"
        cmd = ["qemu-system-aarch64", "-machine", "virt,gic-version=3,highmem=off", "-accel", "tcg,thread="+thread,
               "-cpu", "max", "-smp", "2", "-m", "768", "-nodefaults", "-display", "none",
               "-monitor", "none", "-serial", "stdio", "-nic", "none", "-no-reboot",
               "-kernel", str(kernel / "Image"), "-initrd", str(rd), "-append",
               "console=ttyAMA0 rdinit=/launch loglevel=6 panic=-1 printk.devkmsg=on" +
               (" gpt" if case in FORCE_GPT else ""),
               "-D", str(trace), "-trace", "events=" + str(events), "-device", "ufs,id=ufs0"]
        for n in range(len(units)):
            disk = media / f"lun{n}.raw"
            disk.chmod(0o400)
            cmd += ["-drive", f"if=none,id=drv{n},file={disk},format=raw,readonly=on",
                    "-device", f"ufs-lu,bus=ufs0,drive=drv{n},lun={n}"]
        with log.open("wb") as out, subprocess.Popen(cmd, stdin=subprocess.DEVNULL,
                                                       stdout=out, stderr=subprocess.STDOUT) as proc:
            try:
                deadline = time.monotonic() + (240 if case == DENSE_CASE else 160)
                while time.monotonic() < deadline:
                    data = log.read_bytes()
                    if OK in data:
                        break
                    if b"RMX_TEST_FAIL" in data or proc.poll() is not None:
                        raise RuntimeError("QEMU failed")
                    time.sleep(0.2)
                else:
                    raise TimeoutError("guest did not complete")
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                console = log.read_text(errors="replace")
                print("\n".join(line for line in console.splitlines() if "RMXDEV1:" not in line)[-6500:])
                events_text = trace.read_text(errors="replace") if trace.exists() else ""
                print("UFS trace lines:", len(events_text.splitlines()))
                print("\n".join(events_text.splitlines()[-5:]))
        proof = guest_check(console, units)
        if lp:
            number = LP_INDEX[case]
            disk = next(d for d, lun in proof["lun_by_disk"].items() if lun == 2)
            if console.count(f"RMX_LP_SUPER {disk}{number} entry={number} lun=2\n") != 1:
                raise ValueError("missing or incorrect sparse GPT evidence")
            lp["gpt_entry"] = number
            if case == DENSE_CASE:
                lp["by_name"] = verify_aliases(console, units[2], disk)
                lp["binary_adb_streams"] = verify_streams(console, lp)
                lp["zero_disk_guid"] = True
            verify_mappings(console, lp)
            lp.update(guest_mapping_source="verified super metadata", both_mounted_read_only=True,
                      uid2000_file_hashes_verified=True, uid2000_raw_access_denied=True,
                      mapped_root_pwrite_denied="EPERM")
            proof["logical_partitions"] = lp
        backup = "Primary GPT is invalid, using alternate GPT." in console
        primary = "Alternate GPT is invalid, using primary GPT." in console
        if backup != (case == "backup-recovery") or primary != (case == "alternate-damaged"):
            raise ValueError("unexpected GPT selection")
        proof.update(gpt_option=case in FORCE_GPT, backup_selected=backup, bad_alternate_ignored=primary)
        commands = verify_trace(events_text, len(units))
        commands["kernel_guard"] = verify_guard(console, commands["queries"]["set_flag"])
        if case == "third-lun-gpt":
            if ("RMX_UFS_ADB_SAME_TRANSPORT idle=60 uid=2000 ro=3" not in console or
                    "0f" not in commands["kernel_guard"]["blocked_write_attributes"]):
                raise ValueError("missing authenticated ADB recheck or RTC write denial")
            proof["same_transport_idle_seconds"] = 60
        for u in units:
            if digest((media / f"lun{u['lun']}.raw").read_bytes()) != u["sha256"]:
                raise ValueError("backing image changed")
        return dict(case=case, media=units, guest=proof, trace=commands, backing_unchanged=True,
                    evidence=trace_evidence(events_text, console),
                    tcg_thread=thread, vcpus=2)


def verify_mappings(log, info):
    if log.count("RMX_LP_OK metadata=verified volumes=2 ro=1") != 1:
        raise ValueError("missing LP mapping proof")
    reply = "RMX_LP_ADB_BEGIN\n2000\ndm-0:ro:denied\ndm-1:ro:denied\n"
    for i, vol in enumerate(info["volumes"]):
        dev = f"dm-{i}"
        if log.count(f"RMX_LP_DENIED {dev} pwrite=EPERM\n") != 1:
            raise ValueError("missing mapped device write denial")
        if log.count(f"RMX_UFS_HASH {dev} {vol['image_sha256']}\n") != 1:
            raise ValueError("mapped filesystem hash mismatch")
        msg = f"RMX_LP_MOUNT {vol['name']} {vol['filesystem']} extents={vol['extent_count']} ro=1\n"
        if log.count(msg) != 1:
            raise ValueError("missing read-only mount")
        reply += f"{vol['file_sha256']}  /{vol['name']}/probe.bin\n"
    if log.count(reply + "LP_DONE\n") != 1:
        raise ValueError("authenticated shell could not verify read-only files")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--revision", required=True)
    parser.add_argument("--tools", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    image_hash = kernel_check(args.kernel, args.revision)
    version = subprocess.check_output(["qemu-system-aarch64", "--version"], text=True).splitlines()[0]
    print(version)
    config = (args.kernel / "final.config").read_text().splitlines()
    if not all(f"CONFIG_{option}=y" in config for option in ("BLK_DEV_DM", "EROFS_FS", "EROFS_FS_ZIP", "EXT4_FS")):
        raise ValueError("missing lab logical volume or filesystem support")
    # The previously observed dummy UDC completion failure followed disk reads.
    # Keep the original two-vCPU multithreaded path, repeat fresh guest boots,
    # and run controls with the same guest CPUs on a single TCG thread.
    tests = [run_case(case, args.kernel, args.tools) for case in (*LP_INDEX, *CASES)]
    repeats = []
    for thread, rounds in (("multi", 4), ("single", 1)):
        for index in range(rounds):
            for case in ("primary-damaged", "intact", LP_CASE):
                item = run_case(case, args.kernel, args.tools, thread)
                repeats.append(dict(case=case, round=index+1, tcg_thread=thread, vcpus=item["vcpus"],
                                    verified_devices=item["guest"]["verified_devices"],
                    trace=item["trace"], evidence=item["evidence"], backing_unchanged=item["backing_unchanged"],
                                    authenticated=item["guest"]["authenticated"],
                                    logical_partitions_checked="logical_partitions" in item["guest"]))
    report = dict(passed=True, schema=4, kernel_sha256=image_hash, kernel_revision=args.revision,
                  source_commit=ACK, kernel_release=RELEASE, qemu=version,
                  test_revision=subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip(),
                  init_sha256=digest((args.tools / "init").read_bytes()), synthetic_only=True,
                  physical_usb_tested=False, physical_ufs_tested=False, platform_drivers_executed=False,
                  controller="QEMU PCI UFS", tests=tests, cold_boot_rechecks=repeats)
    args.out.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
