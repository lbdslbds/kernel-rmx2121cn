#!/usr/bin/env python3
"""Recount the saved synthetic UFS and ADB evidence without running a guest."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re

from fixture import CASES, DENSE_CASE, FORCE_GPT, LP_CASE, LP_INDEX, digest, lun_count
from lp_fixture import marker, metadata, PARTS
from lp_layout import require
from qemu_lab import ACK, RELEASE
from trace_check import COMMAND, MANAGEMENT, verify_guard, verify_trace


def recount(item):
    evidence = item["evidence"]
    events, guard = evidence["controller"], evidence["guard"]
    require(isinstance(events, list) and isinstance(guard, list) and
            all(COMMAND.fullmatch(x) or MANAGEMENT.fullmatch(x) for x in events) and
            all(re.fullmatch(r"RMX_UFS_GUARD [^\r\n]+", x) for x in guard), "unexpected trace lines")
    trace = verify_trace("\n".join(events), lun_count(item["case"]))
    trace["kernel_guard"] = verify_guard("\n".join(guard), trace["queries"]["set_flag"])
    require(trace == item["trace"], "saved events disagree with command totals")
    require(sum(trace["scsi_lun_opcode"].values()) + sum(trace["queries"].values()) == len(events),
            "event not counted exactly once")
    require(set(trace["kernel_guard"]["blocked_write_attributes"]) <= {"03", "0d", "0f"},
            "unrecognized rejected query")
    return trace


def inspect_report(report):
    version = report["schema"]
    require(version in (3, 4) and report["passed"] is True and report["synthetic_only"] is True and
            report["controller"] == "QEMU PCI UFS" and report["source_commit"] == ACK and
            report["kernel_release"] == RELEASE and all(report[k] is False for k in
            ("physical_ufs_tested", "physical_usb_tested", "platform_drivers_executed")), "wrong lab")
    for k, length in (("kernel_revision",40), ("test_revision",40), ("kernel_sha256",64), ("init_sha256",64)):
        require(re.fullmatch("[a-f0-9]{%d}" % length, report[k]), "bad provenance field")
    tests, repeats = report["tests"], report["cold_boot_rechecks"]
    require([t["case"] for t in tests] == [*LP_INDEX,*CASES], "incomplete main suite")
    require([(t["case"],t["tcg_thread"],t["round"]) for t in repeats] ==
            [(case,mode,i+1) for mode,n in (("multi",4),("single",1)) for i in range(n)
             for case in ("primary-damaged","intact",LP_CASE)], "incomplete repeat suite")
    by_case = {t["case"]:t for t in tests}
    require(by_case["primary-damaged"]["media"][0]["sha256"] ==
            by_case["backup-recovery"]["media"][0]["sha256"], "GPT fallback used different media")
    for item in tests:
        guest,case,media = item["guest"],item["case"],item["media"]
        require(item["tcg_thread"]=="multi" and len(media)==lun_count(case) and
                sorted(guest["lun_by_disk"].values())==list(range(len(media))), "disk or CPU mismatch")
        require(guest["shell_uid"]==2000 and all(guest[k] is True for k in (
            "authenticated", "high_speed_dummy_usb", "kernel_read_only", "writable_opens_denied",
            "shell_raw_reads_denied")), "missing guest proof")
        devices = []
        for dev,lun in guest["lun_by_disk"].items():
            require(re.fullmatch("sd[abc]",dev) and media[lun]["lun"]==lun, "LUN index")
            devices.append(dev)
            devices.extend(dev+str(p["number"]) for p in media[lun]["partitions"])
        require(len(set(devices))==len(devices) and sorted(devices)==guest["verified_devices"], "block inventory")
        layout = [len(u["partitions"]) for u in media]
        expected = [2, 2]
        if case in ("primary-damaged", "both-damaged"):
            expected = [0, 2]
        elif case in LP_INDEX:
            expected = [0, 0, 64 if case == DENSE_CASE else 1]
        elif case == "third-lun-gpt":
            expected = [0, 0, 2]
        require(layout == expected, "wrong partition layout")
        require(guest["backup_selected"]==(case=="backup-recovery") and guest["gpt_option"]==(case in FORCE_GPT)
                and guest["bad_alternate_ignored"]==(case=="alternate-damaged"), "wrong GPT behavior")
        if case=="third-lun-gpt":
            require(guest["same_transport_idle_seconds"]>=60 and
                    "0f" in item["trace"]["kernel_guard"]["blocked_write_attributes"], "idle or RTC check")
        if case in LP_INDEX:
            lp=guest["logical_partitions"]
            part=media[2]["partitions"][-1]
            require(part["name"]=="super" and part["number"]==lp["gpt_entry"]==LP_INDEX[case] and
                    lp["metadata_sha256"]==digest(metadata()) and lp["both_mounted_read_only"] and
                    lp["uid2000_file_hashes_verified"] and lp["uid2000_raw_access_denied"] and
                    lp["mapped_root_pwrite_denied"]=="EPERM", "logical partition proof")
            for v,(name,kind,step,starts) in zip(lp["volumes"],PARTS,strict=True):
                require(v["name"]==name and v["filesystem"]==kind and v["extent_count"]==len(starts)
                        and v["bytes"]==len(starts)*step*(1<<20) and v["file_sha256"]==digest(marker(name)),
                        "logical volume mismatch")
            erofs,ext4=lp["volumes"]
            require(erofs["header"]["checksum_verified"] and not ext4["header"]["has_journal"]
                    and not ext4["header"]["needs_recovery"], "invalid filesystem flags")
            if case!=LP_CASE:
                require(erofs["header"]["compression_mask"]==1 and
                        ext4["header"]["shared_blocks"] and ext4["shared_file_blocks_verified"]==[0,7],
                        "compressed or shared fixture mismatch")
    dense=by_case[DENSE_CASE]["guest"]["logical_partitions"]
    require(dense["by_name"]==dict(raw_labels=64,aliases=7,denied_paths=71,exact_only=True,
            duplicate_collision_and_invalid_rejected=True,gpt_unchanged=True), "alias evidence")
    transferred=0
    if version==4:
        require(dense["zero_disk_guid"] and len(dense["binary_adb_streams"])==2, "binary checks missing")
        for stream,(name,*_) in zip(dense["binary_adb_streams"],PARTS,strict=True):
            data=marker(name)
            require(stream["name"]==name and stream["bytes"]==len(data) and
                    0 < stream["packets"] <= len(data) <= stream["packets"]*4095 and
                    stream["sha256"]==digest(data), "binary stream mismatch")
            transferred+=len(data)
    for t in repeats:
        require(t["authenticated"] and t["logical_partitions_checked"]==(t["case"]==LP_CASE), "missing repeat proof")
    total=Counter()
    for t in tests+repeats:
        require(t["backing_unchanged"] and t["vcpus"]==2, "changed media or CPU count")
        trace=recount(t)
        total.update(cold_boots=1,reads=sum(trace["read_commands"].values()),
                     writes=trace["media_write_commands"],controller_events=len(t["evidence"]["controller"]),
                     kernel_events=len(t["evidence"]["guard"]),multi=int(t["tcg_thread"]=="multi"),
                     single=int(t["tcg_thread"]=="single"),lp_boots=int(t["case"] in LP_INDEX),
                     fdeviceinit=trace["kernel_guard"]["fdeviceinit_commands"],
                     blocked_attributes=sum(trace["kernel_guard"]["blocked_write_attributes"].values()))
    return dict(total, binary_adb_bytes=transferred, kernel_sha256=report["kernel_sha256"],
                test_revision=report["test_revision"], synthetic_only=True)


def replay(directory):
    lines=(directory/"SHA256SUMS").read_text().splitlines()
    required={"packages.txt","report.json"}
    require(len(lines)==len(required), "bad checksum inventory")
    for line in lines:
        h, name=line.split("  ",1)
        require(name in required and hashlib.sha256((directory/name).read_bytes()).hexdigest()==h,
                "checksum mismatch")
        required.remove(name)
    report=json.loads((directory/"report.json").read_bytes())
    return dict(inspect_report(report), schema=report["schema"])


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory",type=Path)
    parser.add_argument("--image",type=Path)
    parser.add_argument("--test-revision")
    parser.add_argument("--schema",type=int)
    args=parser.parse_args()
    result=replay(args.directory)
    if args.image is not None:
        require(result["kernel_sha256"]==digest(args.image.read_bytes()), "wrong kernel image")
    if args.test_revision is not None:
        require(result["test_revision"]==args.test_revision, "wrong test revision")
    if args.schema is not None:
        require(result["schema"]==args.schema, "wrong evidence schema")
    print(json.dumps(result,indent=2))
