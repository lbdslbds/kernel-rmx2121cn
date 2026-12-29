#!/usr/bin/env python3
"""Run the exact ARM64 init and a separate test-only USB host on disposable PCI UFS media."""
import argparse
from collections import Counter
import gzip
import hashlib
import json
from pathlib import Path
import re
import stat
import struct
import subprocess
import tempfile
import time

import fixture
import lp_fixture
from trace_check import COMMAND
from qemu_lab import archive_entries, make_newc, inspect_newc, kernel_check, verify_trace, verify_guard

LAB_REV = "043ddb17acf9d265510e33d4bc0b2961b981319f"
LAB_SHA = "a4e2d39f3f27bbeb30485dc7dd01b3bbfa40fd8072d3c0f1bb13f544d113c7a2"
PAGE = 4096
NONCE = bytes(range(16,32))
TOKEN = bytes(range(1,17))


def require(ok, label):
    if not ok:
        raise RuntimeError(label)


def checksum(b):
    return hashlib.sha256(b).hexdigest()


def build_media(tmp, negative):
    root = tmp/"fs"
    objects = {"/system/bin/init": b"\x7fELF"+hashlib.shake_256(b"synthetic init").digest(1780000),
               "/system/etc/hosts": b"127.0.0.1 localhost\n", "/system/build.prop": b"synthetic=1\n"*2400,
               "/system/bin/sh": b"NEVER EXECUTE"*22000}
    for name, data in objects.items():
        dest = root/name[1:]
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
        dest.chmod(0o644)
    (root/"init").symlink_to("/system/bin/init")
    volume = tmp/"image"
    subprocess.run(["mkfs.erofs","-zlz4","-C","16384","-T","1700000000","-U",
                    "2295015a-5734-43d9-b8f8-d3cb43d4d76c",volume,root],check=True)
    lp_fixture.PARTS = (("system","erofs",4,(1,)),)
    payload = bytearray(lp_fixture.SIZE)
    meta = lp_fixture.metadata()
    payload[:len(meta)] = meta
    fs = volume.read_bytes()
    require(0 < len(fs) <= 4<<20, "synthetic EROFS bounds")
    payload[1<<20:(1<<20)+len(fs)] = fs
    objects["system"] = payload[1<<20:5<<20]
    disk, _ = fixture.make_unit(2,fixture.DENSE_CASE,payload)
    total = len(disk)//PAGE
    gpt = [0,1,2,3,4,5,total-8,total-7,total-6,total-5,total-1]
    pages = gpt + [256+n for n in (1,2,3,19,35,51)]
    def digest(seq):
        return hashlib.sha256(b"".join(struct.pack(">I",b)+disk[b*PAGE:(b+1)*PAGE] for b in seq)).digest()
    layout = digest(pages)
    plan = b"RMXMAP01" + TOKEN + struct.pack(">6I",total,256,4096,256,1024,64) + layout
    if negative:
        payload[(51*PAGE)+160] ^= 1
    units = fixture.prepare(tmp/"media",fixture.DENSE_CASE,payload)
    return plan, units, objects, digest(gpt).hex()


def make_rd(tmp, tools, negative, plan):
    key = tmp/"test-key.pem"
    subprocess.run(["openssl","genpkey","-algorithm","RSA","-out",key,"-pkeyopt","rsa_keygen_bits:2048"],
                   check=True,stderr=subprocess.DEVNULL)
    pub = subprocess.check_output(["openssl","pkey","-in",key,"-pubout"])
    entries = archive_entries((tools/"init").read_bytes())
    for folder in ("bin","config","ffs","simulated"):
        entries.append((folder,stat.S_IFDIR|0o755,b"",0,0))
    for path, mode, data in [("test-only.pem",0o400,key.read_bytes()),("host.pem",0o400,pub),
                             ("bin/busybox",0o755,(tools/"busybox").read_bytes()),
                             ("launch",0o700,(tools/"host").read_bytes()),("ufs.plan",0o400,plan),
                             ("simulated/rmx_ro_step",0o200,b"")]:
        entries.append((path,stat.S_IFREG|mode,data,0,0))
    if negative:
        entries.append(("invalid-metadata",stat.S_IFREG|0o400,b"",0,0))
    for a in ("sh","uname","id","cat","grep","sleep","sha256sum"):
        entries.append(("bin/"+a,stat.S_IFLNK|0o777,b"busybox",0,0))
    rd = make_newc(entries)
    inspect_newc(rd,entries)
    (tmp/"rd.gz").write_bytes(gzip.compress(rd,compresslevel=3))


def verify_queue(s, events, negative):
    counts = Counter()
    for line in events.splitlines():
        require("ufs_exec_query_cmd" not in line,"unexpected management command")
        if "ufs_exec_scsi_cmd" in line:
            match = COMMAND.search(line)
            require(match and "slot 0," in line, "unknown slot or trace")
            lun, op = (int(x,16) for x in match.groups())
            require(lun==2 and op in {0,3,0x12,0x25,0x9e,0x28,0x88}, "unexpected LUN/opcode or stream hint query")
            counts[f"{lun:02x}:{op:02x}"] += 1
    stages = [{key:int(value) for key,value in (pair.split("=") for pair in row.split()[1:])}
              for row in s.splitlines() if row.startswith("RMXRO1 ")]
    require([st["step"] for st in stages] == ([1,2,3,9] if negative else [1,2,3,4,5,5,9]), "kernel steps")
    require([st["volume"] for st in stages] == ([0]*4 if negative else [0,0,0,0,0,1,1]),
            "missing or premature mounted idle boundary")
    for st in stages:
        require(not any(st[k] for k in ("err","fault","denied","rescue")) and
                st["issued"]==st["done"]==st["irqs"],"unbalanced completion")
    last = stages[-1]
    sense = re.findall("virtual SCSI sense opcode=(..) key=(..) asc=(..) ascq=(..)",s)
    require(last["bad"]==len(sense) and last["bad"]<=last["identify"] and
            all(op=="00" and key=="06" for op,key,_,_ in sense),
            "unexpected SCSI condition")
    require(last["done"]==sum(counts.values()) and last["stopped"]==1 and not last["owned"] and
            last["pgpt"]>=11 and last["plp"]==6 and (last["psystem"]==0 if negative else
            last["psystem"]>=1024) and counts["02:12"] and counts["02:28"]+counts["02:88"],
            "invalid final counter or command trace")
    return dict(scsi_lun_opcode=dict(counts),queries={},media_write_commands=0,sense=sense),stages


def exercise(kernel, tools, negative, threading, guarded=False):
    with tempfile.TemporaryDirectory(prefix="ro-lab-") as directory:
        tmp = Path(directory)
        plan, units, objects, gpt = build_media(tmp,negative)
        make_rd(tmp,tools,negative,plan)
        (tmp/"events").write_text("ufs_exec_scsi_cmd\nufs_exec_query_cmd\n")
        cmd = ["qemu-system-aarch64","-machine","virt,gic-version=3,highmem=off",
               "-accel","tcg,thread="+threading,"-cpu","max","-smp","2","-m","768","-nodefaults",
               "-display","none","-monitor","none","-serial","stdio","-nic","none","-no-reboot",
               "-kernel",kernel/"Image","-initrd",tmp/"rd.gz","-append",
               "console=ttyAMA0 rdinit=/launch loglevel=6 panic=-1 printk.devkmsg=on",
               "-D",tmp/"trace","-trace","events="+str(tmp/"events"),"-device","ufs,id=ufs0"]
        for i in range(3):
            disk = tmp/"media"/f"lun{i}.raw"
            disk.chmod(0o400)
            cmd += ["-drive",f"if=none,id=drv{i},file={disk},format=raw,readonly=on",
                    "-device",f"ufs-lu,bus=ufs0,drive=drv{i},lun={i}"]
        ok = "RMX_NEGATIVE_OK" if negative else "RMX_RO_TEST_OK"
        log = tmp/"console"
        with log.open("wb") as output, subprocess.Popen(cmd,stdin=subprocess.DEVNULL,
                                                        stdout=output,stderr=subprocess.STDOUT) as p:
            try:
                deadline = time.monotonic()+90
                while time.monotonic()<deadline:
                    raw = log.read_bytes()
                    if ok.encode() in raw or b"RMX_TEST_FAIL" in raw or p.poll() is not None:
                        break
                    time.sleep(.15)
            finally:
                if p.poll() is None:
                    p.terminate()
                    p.wait(timeout=10)
        s = log.read_text(errors="replace")
        print("\n".join(row for row in s.splitlines() if "RMXDEV1:" not in row)[-5000:])
        events = (tmp/"trace").read_text(errors="replace")
        if guarded:
            print("Virtual opcode counts:",dict(Counter(row.split("ufs_exec_scsi_cmd ")[-1]
                  for row in events.splitlines() if "ufs_exec_scsi_cmd" in row)))
        require(s.count(ok)==1 and not any(x in s for x in ("RMX_TEST_FAIL","Kernel panic","Call trace:",
                "WARNING: CPU","Oops:","I/O error, dev","LEAK")),"incomplete or unsafe guest")
        require("gpt="+gpt in s and "private\nrejected\nEND1" in s, "ordered input and GPT")
        if guarded:
            trace,guard = verify_queue(s,events,negative)
        else:
            trace = verify_trace(events,3)
            guard = verify_guard(s,trace["queries"]["set_flag"])
        for i,u in enumerate(units):
            require(checksum((tmp/"media"/f"lun{i}.raw").read_bytes())==u["sha256"],"changed backing")
        result = dict(negative=negative,threading=threading,backing_unchanged=True,trace=trace,guard=guard,
                      three_luns=True,uid=2000,wrong_token_and_order_rejected=True)
        if guarded:
            result.update(qemu_empty_sense_fix="normalized empty QEMU segment" in s)
        if negative:
            require("cleanup=0 mapped=0 mounted=0" in s and "RMXMAP1 step=5" not in s,"negative guard")
            result.update(metadata_rejected=True)
        else:
            require("metadata="+plan[48:].hex() in s and "sectors=8192 target=linear ro=1" in s and
                    "mounted=0 mapped=0 stopped=1" in s and "CLEAN\n" in s, "LP or cleanup")
            flags = "path=/system_root type=erofs ro=1 nosuid=1 nodev=1 noexec=1 blocksize=4096"
            checks = [row for row in s.splitlines() if row.startswith(("path=", "RMXMAP1 step=5",
                      "RMXMAP1 step=6", "RMXMAP1 step=9", "object=system "))]
            require(len(checks)==8 and checks[:5]==["RMXMAP1 step=5",flags,"RMXMAP1 step=6",flags,flags]
                    and checks[5].startswith("object=system ") and checks[6:]==[flags,"RMXMAP1 step=9"],
                    "mount flags before and after the mounted idle boundary and volume read")
            rows = re.findall(r"^object=(\S+) bytes=(\d+) sha256=([a-f0-9]{64}) bound=([a-f0-9]{64})$",s,re.M)
            expected = [(k,str(len(v)),checksum(v),checksum(NONCE+k.encode()+b"\0"+v)) for k,v in objects.items()]
            require(sorted(expected)==sorted(rows),"content proof")
            for k in ("/system/etc/hosts","/system/bin/init"):
                require(checksum(objects[k])+"  /system_root"+k in s,"unprivileged VFS verification")
            result.update(mounted=True,read_only=True,unmounted=True,dm_removed=True,objects=len(rows),
                          bytes=len(objects["system"]),shell_raw_access_denied=True)
        return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernel",type=Path)
    parser.add_argument("tools",type=Path)
    parser.add_argument("out",type=Path)
    parser.add_argument("--guarded",action="store_true")
    args = parser.parse_args()
    if args.guarded:
        m = json.loads((args.kernel/"build-manifest.json").read_bytes())
        LAB_SHA = checksum((args.kernel/"Image").read_bytes())
        LAB_REV = m["build_definitions_commit"]
        require(m["simulated_ro_host"] and m["storage_policy"]["simulated"] and
                m["kernel_release"]=="6.18.33-rmx2121-ro-sim" and
                LAB_SHA==m["files"]["Image"]["sha256"] and not m.get("measured_fdt_layout"),
                "not the isolated PCI simulation")
    else:
        require(kernel_check(args.kernel,LAB_REV)==LAB_SHA,"unexpected lab image")
    tests = [exercise(args.kernel,args.tools,bad,mode,args.guarded)
             for bad,mode in ((False,"single"),(True,"single"),(False,"multi"))]
    result = dict(lab_revision=LAB_REV,kernel_sha256=LAB_SHA,simulated=True,
                  init_sha256=checksum((args.tools/"init").read_bytes()),tests=tests,
                  real_mmio_tested=False,phone_driver_tested=False,guarded_queue=args.guarded,
                  stage_control="PCI UFS" if args.guarded else "RAM sink",passed=True)
    args.out.write_text(json.dumps(result,indent=2)+"\n")
