#!/usr/bin/env python3
"""Pin the two SCSI/UFS sources and explicitly isolate the handoff build."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

HERE = Path(__file__).resolve().parent
CORE = "drivers/ufs/core/ufshcd.c"
DISK = "drivers/scsi/sd.c"
CONFIG = "drivers/ufs/Kconfig"
PINS = {CORE: "adbd577432025aa732ba57759d87e3f19041fc945fab73c85e5b95edf77c5898",
        DISK: "53dd5c28703698c5a90aa10d8aada073cedbcb3693b1cd738df01d8ea56eb7e9",
        CONFIG: "148886682f09c486eea3ae2ee7706882659189058f11fbe925cdbedf2744b7a3"}
PROTOTYPES = """
#include <scsi/scsi_devinfo.h>
/* This configuration has exactly one host and no management interface. */
static struct scsi_host_template rmx_ro_template;
static bool rmx_admit_cmd(struct ufs_hba *hba, struct scsi_cmnd *cmd, int tag);
static bool rmx_ring_ok(struct ufs_hba *hba, struct ufshcd_lrb *lrb);
static void rmx_reject_mapped(struct ufs_hba *hba, struct ufshcd_lrb *lrb);
static void rmx_watch_transfer(void);
static void rmx_check_reply(struct ufshcd_lrb *lrb);
static void rmx_deny_management(void);
int __init rmx_ro_register(u32 cap);
"""


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def once(src, old, new):
    if src.count(old) != 1:
        raise ValueError("ambiguous insertion point: " + old[:80])
    return src.replace(old, new)


def generate(base, mtk=False, cold=False):
    if cold and not mtk:
        raise ValueError("cold setup requires the dedicated restart build")
    if {name: sha(data) for name, data in base.items()} != PINS:
        raise ValueError("unexpected ACK revision or dirty input")
    core = base[CORE].decode()
    if core.count("ufshcd_send_command(hba,") != 2 or core.count("REG_UTP_TRANSFER_REQ_DOOR_BELL);") < 1:
        raise ValueError("unexpected command submission sites")
    hdr = "#include <trace/hooks/ufshcd.h>\n"
    core = once(core, hdr, hdr + PROTOTYPES)
    if mtk:
        core = once(core, hdr, hdr + """
#ifndef CONFIG_RMX_UFS_MTK_PM
#error MT6885 restart selected without the matching configuration
#endif
static bool rmx_mtk_may_compose(struct ufs_hba *hba);
static int rmx_mtk_issue(struct ufs_hba *hba, struct ufshcd_lrb *lrb, u32 tag);
""")
        at = "\terr = ufshcd_compose_dev_cmd(hba, lrbp, cmd_type, tag);"
        core = once(core, at, """	if (!rmx_mtk_may_compose(hba)) {
		rmx_deny_management();
		return -EPERM;
	}
""" + at)
    core = once(core, "scsi_host_alloc(&ufshcd_driver_template,", "scsi_host_alloc(&rmx_ro_template,")
    core = once(core, "hba->mcq_capabilities = ufshcd_readl(hba, REG_MCQCAP);",
                "hba->mcq_capabilities = 0; /* legacy host, never read MCQ registers */")
    core = once(core, "\tufshcd_lu_init(hba, sdev);\n\n\tufshcd_setup_links(hba, sdev);",
                """	if (IS_ENABLED(CONFIG_RMX_UFS_RO)) {
		if (sdev->lun != 2)
			return -ENODEV;
		sdev->allow_restart = 0;
		sdev->skip_vpd_pages = 1;
		sdev->no_read_capacity_16 = 1;
		sdev->skip_ms_page_8 = 1;
		sdev->skip_ms_page_3f = 1;
		scsi_change_queue_depth(sdev, 1);
	} else {
		ufshcd_lu_init(hba, sdev);
		ufshcd_setup_links(hba, sdev);
	}""")
    # scsi_add_lun assigns sdev_bflags after sdev_init but before sdev_configure.
    # Permanent stream hints have no role on a forced read-only disk.
    anchor = "\tlim->dma_pad_mask = PRDT_DATA_BYTE_COUNT_PAD - 1;"
    core = once(core, anchor, anchor + """
	if (IS_ENABLED(CONFIG_RMX_UFS_RO))
		sdev->sdev_bflags |= BLIST_SKIP_IO_HINTS;""")
    anchor = "\tstruct ufs_hw_queue *hwq = NULL;\n\n\tswitch (hba->ufshcd_state) {"
    core = once(core, anchor, """	struct ufs_hw_queue *hwq = NULL;

	if (!rmx_admit_cmd(hba, cmd, tag)) {
		set_host_byte(cmd, DID_BAD_TARGET);
		scsi_done(cmd);
		return 0;
	}

	switch (hba->ufshcd_state) {""")
    anchor = "\tufshcd_add_query_upiu_trace(hba, UFS_QUERY_SEND, lrbp->ucd_req_ptr);"
    core = once(core, anchor, ("""	if (IS_ENABLED(CONFIG_RMX_UFS_MTK_PM))
		return rmx_mtk_issue(hba, lrbp, tag);
""" if mtk else "") + """	if (IS_ENABLED(CONFIG_RMX_UFS_RO)) {
		rmx_deny_management();
		return -EROFS;
	}
""" + anchor)
    anchor = "\t\t__set_bit(lrbp->task_tag, &hba->outstanding_reqs);"
    core = once(core, anchor, """		if (!rmx_ring_ok(hba, lrbp)) {
			spin_unlock_irqrestore(&hba->outstanding_lock, flags);
			rmx_reject_mapped(hba, lrbp);
			return;
		}
""" + anchor)
    anchor = "\t\t\t      REG_UTP_TRANSFER_REQ_DOOR_BELL);\n\t\tspin_unlock_irqrestore(&hba->outstanding_lock, flags);"
    core = once(core, anchor, anchor + "\n\t\trmx_watch_transfer();")
    anchor = "\t\tcmd->result = ufshcd_transfer_rsp_status(hba, lrbp, cqe);"
    core = once(core, anchor, anchor + "\n\t\trmx_check_reply(lrbp);")
    core = once(core, "ufshcd_is_exception_event(lrbp->ucd_rsp_ptr))",
                "!IS_ENABLED(CONFIG_RMX_UFS_RO) &&\n\t\t\t    ufshcd_is_exception_event(lrbp->ucd_rsp_ptr))")
    core += '\n#include "ro-core.h"\n#include "ro-control.h"\n'
    # Enforce read-only on every revalidation before device_add_disk().
    disk = once(base[DISK].decode(), "\t\tsd_read_write_protect_flag(sdkp, buffer);",
                """		if (IS_ENABLED(CONFIG_RMX_UFS_RO)) {
			sdkp->write_prot = 1;
			set_disk_ro(sdkp->disk, 1);
		} else {
			sd_read_write_protect_flag(sdkp, buffer);
		}""")
    cfg = base[CONFIG] + b'\nconfig RMX_UFS_RO\n\tbool "RMX inherited read-only UFS diagnostic"\n\tdepends on SCSI_UFSHCD=y && BLK_DEV_SD=y && !PCI && !MODULES\n'
    out = {CORE: core.encode(), DISK: disk.encode(), CONFIG: cfg}
    if mtk:
        out[CONFIG] += b'\nconfig RMX_UFS_MTK_PM\n\tbool "MT6885 UFS link restart and controlled PM"\n\tdepends on RMX_UFS_RO && ARM64 && PM && HAVE_ARM_SMCCC\n'
        headers = ["mtk-init.h", "mtk-link.h", "mtk-mgmt.h"]
        if cold:
            out[CONFIG] += b'\nconfig RMX_UFS_COLD\n\tbool "MT6885 host clocks and M-PHY initialization"\n\tdepends on RMX_UFS_MTK_PM\n'
            headers.extend(["mt6885-phy.h", "mt6885-power.h", "mt6885-platform.h"])
        for name in headers:
            out["drivers/ufs/core/" + name] = (HERE / name).read_bytes().replace(b"\r\n", b"\n")
    for name in ("ro-core.h", "ro-control.h", "ro-policy.h", "ro-handoff.h"):
        out["drivers/ufs/core/" + name] = (HERE / name).read_bytes().replace(b"\r\n", b"\n")
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("source", type=Path)
    p.add_argument("record", type=Path)
    p.add_argument("--restore", action="store_true")
    p.add_argument("--qemu", action="store_true")
    p.add_argument("--mtk", action="store_true")
    p.add_argument("--cold", action="store_true")
    args = p.parse_args()
    if args.qemu and args.mtk:
        p.error("the physical MT6885 control plane is not a PCI controller")
    base = {n: subprocess.check_output(["git", "-C", args.source, "show", "HEAD:" + n]) for n in PINS}
    outputs = generate(base, args.mtk, args.cold)
    if args.qemu:
        from ro_sim import simulate
        outputs = simulate(outputs, once)
    record = dict(before=PINS, after={n: sha(b) for n, b in outputs.items()},
                  host="rmx-ufshcd-ro", queue_depth=1, dma_bits=32,
                  lun=2, hci_version="2.0", management=False, media_writes=False)
    if args.qemu:
        record.update(host="rmx-virtual-ufs", simulated=True)
    if args.mtk:
        record.update(management=["NOP", "SET_FLAG(fDeviceInit)", "READ_FLAG(fDeviceInit)",
                                  "READ_DESC(device)", "READ_DESC(unit2)"],
                      inherited_link=False, mtk_reset=True, hibern8=True, refclock=True)
    if args.cold:
        record.update(host_clock_cycle=True, unipro_reset=True, mphy_reset=True, mphy_lanes=2,
                      regulator_enable_only=False, voltage_changes=True, live_voltage_changes=False,
                      off_selectors=["VA12", "VUFS", "VEMC"], regulator_disable=False,
                      shared_pll_retune=False, mainpll_div12=True, ckgen_meter=51)
    for name, data in outputs.items():
        dest = args.source / name
        expected = data if args.restore else base.get(name)
        if (dest.read_bytes() if dest.exists() else None) != expected:
            raise ValueError("unexpected source change " + name)
    if args.restore:
        if json.loads(args.record.read_bytes()) != record:
            raise ValueError("UFS source digest changed during build")
        for name in outputs:
            dest = args.source / name
            if name in base:
                dest.write_bytes(base[name])
            else:
                dest.unlink()
    else:
        with args.record.open("x") as stream:
            json.dump(record, stream, indent=2)
        for name, data in outputs.items():
            (args.source / name).write_bytes(data)


if __name__ == "__main__":
    main()
