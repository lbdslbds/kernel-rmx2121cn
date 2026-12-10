/* SPDX-License-Identifier: GPL-2.0-only */
/* Short observation of the USB prerequisites in the dedicated RMX2121 build. */
#include <linux/bitfield.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/mt6359/registers.h>
#include <linux/mfd/mt6359p/registers.h>
#include <linux/sizes.h>

/* OEM drivers/soc/mediatek/mtk-pmic-wrap.c, mt6885_regs, ARB_V3.
 * The separate legacy pmic_wrap HAL is disabled in the shipping config.
 * This diagnostic owns SWINF2 only while the full wrapper driver is absent.
 */
#define RMX_PMIF_INIT_DONE	0x000
#define RMX_PMIF_ACC		0xc80
#define RMX_PMIF_RDATA		0xc94
#define RMX_PMIF_VLD_CLR	0xca4
#define RMX_PMIF_STA		0xca8
#define RMX_PMIF_READY		BIT(15)
#define RMX_PMIF_FSM		GENMASK(3, 1)
#define RMX_PMIF_IDLE		0
#define RMX_PMIF_VALID		6
#define RMX_PWRAP_DEW_READ_TEST	0x040e
#define RMX_PWRAP_DEW_TEST_VALUE 0x5aa5

static bool rmx_usb_handoff_matches __initdata;

static int __init rmx_pmif_wait(void __iomem *base, u32 expected)
{
	u32 status;
	int err;

	err = readl_poll_timeout(base + RMX_PMIF_STA, status,
				!(status & RMX_PMIF_READY) ||
				FIELD_GET(RMX_PMIF_FSM, status) == expected,
				5, 1000);
	if (!(status & RMX_PMIF_READY))
		err = -ENODEV;
	if (err)
		pr_info("rmx-usb-power: SWINF2 expected=%u status=%#x err=%d\n",
			expected, status, err);
	return err;
}

static int __init rmx_pmic_read(void __iomem *base, u16 address, u16 *result)
{
	u16 data;
	int err;

	if (address & 1)
		return -EINVAL;
	err = rmx_pmif_wait(base, RMX_PMIF_IDLE);
	if (err)
		return err;

	/* ARB v3 uses the byte address directly. Bit 29 stays clear for reads.
	 * Never discard an earlier transaction or change the PMIC write latch.
	 */
	writel(address, base + RMX_PMIF_ACC);
	err = rmx_pmif_wait(base, RMX_PMIF_VALID);
	if (err)
		return err;
	data = readl(base + RMX_PMIF_RDATA) & 0xffff;
	writel(1, base + RMX_PMIF_VLD_CLR);
	err = rmx_pmif_wait(base, RMX_PMIF_IDLE);
	if (!err)
		*result = data;
	return err;
}

static void __init rmx_pmic_readout(void __iomem *base)
{
	u32 init = readl(base + RMX_PMIF_INIT_DONE);
	u32 status = readl(base + RMX_PMIF_STA);
	u16 test, chip, vusb, va09, usb_ctl, usb_alt, va_ctl, va_sel;
	bool is_mt6359p;
	int err;

	pr_info("rmx-usb-power: PMIF-v3 init=%#x swinf2=%#x\n", init, status);
	if (!init || !(status & RMX_PMIF_READY))
		return;

	err = rmx_pmic_read(base, RMX_PWRAP_DEW_READ_TEST, &test);
	if (err || test != RMX_PWRAP_DEW_TEST_VALUE) {
		pr_info("rmx-usb-power: PMIC read-only self-test did not match (err=%d)\n", err);
		return;
	}

	err = rmx_pmic_read(base, MT6359P_HWCID, &chip);
	if (err || (chip >> 8) != 0x59) {
		pr_info("rmx-usb-power: MT6359 family not confirmed (err=%d)\n", err);
		return;
	}
	pr_info("rmx-usb-power: DEW=0x%04x HWCID=0x%04x\n", test, chip);
	is_mt6359p = chip >= MT6359P_CHIP_VER;
	err = rmx_pmic_read(base, is_mt6359p ? MT6359P_DA_VUSB_B_EN_ADDR :
					       MT6359_DA_VUSB_B_EN_ADDR, &vusb);
	if (!err)
		err = rmx_pmic_read(base, is_mt6359p ? MT6359P_DA_VA09_B_EN_ADDR :
						       MT6359_DA_VA09_B_EN_ADDR, &va09);
	if (err) {
		pr_info("rmx-usb-power: PMIC observation failed: %d\n", err);
		return;
	}
	pr_info("rmx-usb-power: MT6359 cid=0x%04x vusb-enable=%u va09-enable=%u\n",
		chip, !!(vusb & BIT(0)), !!(va09 & BIT(0)));
	if (!is_mt6359p)
		return;

	/* Capture requested enables separately from the live monitor bits. */
	err = rmx_pmic_read(base, MT6359P_RG_LDO_VUSB_EN_0_ADDR, &usb_ctl);
	if (!err)
		err = rmx_pmic_read(base, MT6359P_RG_LDO_VUSB_EN_1_ADDR, &usb_alt);
	if (!err)
		err = rmx_pmic_read(base, MT6359P_RG_LDO_VA09_EN_ADDR, &va_ctl);
	if (!err)
		err = rmx_pmic_read(base, MT6359P_RG_VA09_VOSEL_ADDR, &va_sel);
	if (err) {
		pr_info("rmx-usb-power: PMIC control read failed: %d\n", err);
		return;
	}
	pr_info("rmx-usb-power: vusb-en0=%u vusb-en1=%u va09-en=%u va09-sel=%u\n",
		!!(usb_ctl & BIT(0)), !!(usb_alt & BIT(15)), !!(va_ctl & BIT(0)),
		(unsigned int)((va_sel >> MT6359_RG_VA09_VOSEL_SHIFT) &
			       MT6359_RG_VA09_VOSEL_MASK));
}

static int __init rmx_usb_power_readout(void)
{
	void __iomem *infra;
	void __iomem *pwrap;
	u32 usb_gates, pmic_gates;

	if (!rmx_usb_handoff_matches) {
		pr_info("rmx-usb-power: firmware nodes do not match\n");
		return 0;
	}

	infra = ioremap(0x10001000, SZ_4K);
	if (!infra)
		return 0;
	pmic_gates = readl(infra + 0x90);
	usb_gates = readl(infra + 0xac);
	iounmap(infra);
	pr_info("rmx-usb-power: sys_ck-enabled=%u rel_clk-enabled=%u pmic-ap-clock-enabled=%u\n",
		!(usb_gates & BIT(1)), !(usb_gates & BIT(31)), !(pmic_gates & BIT(1)));

	if (pmic_gates & BIT(1)) {
		pr_info("rmx-usb-power: PMIC AP clock is gated\n");
		return 0;
	}

	pwrap = ioremap(0x10026000, SZ_4K);
	if (pwrap) {
		rmx_pmic_readout(pwrap);
		iounmap(pwrap);
	}
	return 0;
}
late_initcall(rmx_usb_power_readout);
