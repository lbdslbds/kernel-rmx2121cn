"""QEMU-only PCI transport for the exact queue admission and completion code.

Emulate firmware prerequisites and normalize QEMU's double-swapped segment length.
Never load a phone tree, install a phone match, or adjust the command policy.
"""
from pathlib import Path

HERE = Path(__file__).resolve().parent

PCI = """
static int rmx_lab_pci_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	int err;
	u32 status;

	if (rr.pdev || pdev->vendor != 0x1b36 || pdev->device != 0x0013)
		return -ENODEV;
	err = pcim_enable_device(pdev);
	if (err)
		return err;
	err = pci_request_region(pdev, 0, "rmx-virtual-ufs");
	if (err)
		return err;
	rr.mmio = pci_iomap(pdev, 0, 0);
	if (!rr.mmio)
		return -ENODEV;
	pci_set_master(pdev);
	rr.irq = pdev->irq;
	/* QEMU starts without a firmware driver. Only this test stub brings
	 * up the simulated link. It sends no UPIU or media command.
	 */
	writel(1, rr.mmio + RMX_CE);
	writel(UIC_CMD_DME_LINK_STARTUP, rr.mmio + REG_UIC_COMMAND);
	if (readl_poll_timeout(rr.mmio + RMX_CS, status, status == 15, 100, 50000))
		return -EIO;
	writel(1, rr.mmio + RMX_TRS);
	rr.io = (struct rmx_handoff) {
		.cap = rmx_readl(RMX_CAP), .rd = rmx_readl, .wr = rmx_writel,
		.power = rmx_power, .settle = rmx_settle,
	};
	rr.pdev = pdev;
	rr.stage = 1;
	err = sysfs_create_file(kernel_kobj, &rmx_ro_status_attr.attr);
	if (err)
		return err;
	return sysfs_create_file(kernel_kobj, &rmx_ro_step_attr.attr);
}

static const struct pci_device_id rmx_test_pci_ids[] = {
	{ PCI_DEVICE(0x1b36, 0x0013) }, { }
};

static struct pci_driver rmx_lab_pci_driver = {
	.name = "rmx-virtual-ufs",
	.probe = rmx_lab_pci_probe,
	.id_table = rmx_test_pci_ids,
};
module_pci_driver(rmx_lab_pci_driver);
"""


def simulate(out, once):
    k = "drivers/ufs/Kconfig"
    out[k] = once(out[k],b" && !PCI && !MODULES",b" && PCI && USB_DUMMY_HCD && !MODULES")
    h = "drivers/ufs/core/ro-core.h"
    text = out[h].decode()
    text = once(text, "#include <linux/platform_device.h>", "#include <linux/pci.h>\n#include <linux/iopoll.h>")
    # hw/ufs/lu.c ufs_build_scsi_response_upiu() applies cpu_to_be16
    # before hw/ufs/ufs.c ufs_build_upiu_header() applies it a second time.
    # Accept only the two exact frame shapes with an independent sense
    # length. QEMU also sets the UFS response byte to FAIL on CHECK CONDITION.
    # Keep the real SCSI error and sense buffer for the midlayer to handle.
    text = once(text, "\tWRITE_ONCE(rr.last_result, cmd->result);",
                """	bool lab_sense = !media && seg == 0x1400 && cmd->result == SAM_STAT_CHECK_CONDITION &&
		p->header.status == SAM_STAT_CHECK_CONDITION && p->header.response == 1 &&
		be16_to_cpu(p->sr.sense_data_len) == 18 &&
		(p->sr.sense_data[0] & 0x7f) == 0x70;

	if (seg == 0x200 && !cmd->result && !p->sr.sense_data_len &&
	    !p->header.status && !p->header.response) {
		pr_notice_once("virtual UFS normalized empty QEMU segment 512 -> 2\\n");
		seg = 2;
	} else if (lab_sense) {
		pr_notice("virtual SCSI sense opcode=%02x key=%02x asc=%02x ascq=%02x\\n",
			  cmd->cmnd[0], p->sr.sense_data[2] & 15,
			  p->sr.sense_data[12], p->sr.sense_data[13]);
		seg = 20;
	}
	WRITE_ONCE(rr.last_result, cmd->result);""")
    text = once(text, "p->header.response || (p->header.flags",
                "(p->header.response && !lab_sense) || (p->header.flags")
    text = once(text, "\n\t\trmx_fault(4);",
                """
		pr_err("virtual response op=%x rsp=%x status=%x seg=%u slen=%u flags=%x first=%x\\n",
		       cmd->cmnd[0], p->header.response, p->header.status, seg,
		       be16_to_cpu(p->sr.sense_data_len), p->header.flags, p->sr.sense_data[0]);
		rmx_fault(4);""")
    text = once(text, "\tatomic_cmpxchg(&rr.fault, 0, n);",
                """	if (!atomic_cmpxchg(&rr.fault, 0, n))
		pr_err("virtual UFS fault=%d site=%u opcode=%x len=%u issued=%d done=%d irq=%d\\n",
		       n, rr.site, rr.last_op, rr.last_len, atomic_read(&rr.issued),
		       atomic_read(&rr.completed), atomic_read(&rr.irqs));""")
    text = once(text, "IS_ENABLED(CONFIG_PCI)", "!IS_ENABLED(CONFIG_PCI)")
    text = text.replace("struct platform_device *pdev", "struct pci_dev *pdev")
    text = once(text, "\treturn readl(rr.mmio + reg);",
                """	if (reg == RMX_REF)
		return 3;
	if (reg == RMX_VER)
		return 0x200;
	if (reg == RMX_MRS)
		return simulated_tm;
	return readl(rr.mmio + reg);""")
    text = once(text, "static u32 rmx_readl", "static u32 simulated_tm = 1;\nstatic u32 rmx_readl")
    text = once(text, "\twritel(value, rr.mmio + reg);",
                """	if (reg == RMX_MRS)
		simulated_tm = value;
	else
		writel(value, rr.mmio + reg);""")
    text = text[:text.index("static bool rmx_power(void)")] + "static bool rmx_power(void) { return true; }\n\n" + text[text.index("static void rmx_settle"):]
    text = once(text,"\tstruct resource *res;\n","")
    text = once(text,"\tstruct irq_data *data;\n","")
    text = text[:text.index("\tres = platform_get_resource")] + text[text.index("\trr.site = 4;"):]
    text = once(text,"hba->ufs_version = ufshcd_get_ufs_version(hba);",
                "hba->ufs_version = ufshci_version(2, 0);")
    text = once(text, 'IRQF_ONESHOT, "rmx-ufshcd-ro"',
                'IRQF_SHARED | IRQF_ONESHOT, "rmx-virtual-ufs"')
    out[h] = text.encode()
    ctl = "drivers/ufs/core/ro-control.h"
    out[ctl] = out[ctl].split(b"static int rmx_ro_probe(")[0] + PCI.encode()
    if b"mediatek,ufshci" in out[ctl] or b"0x10001000" in out[h]:
        raise ValueError("phone resources in QEMU host")
    return out
