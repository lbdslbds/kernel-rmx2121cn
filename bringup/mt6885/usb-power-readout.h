/* SPDX-License-Identifier: GPL-2.0-only */
/* Short observation of the USB prerequisites in the dedicated RMX2121 build. */
#include <linux/bitfield.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/mt6359/registers.h>
#include <linux/mfd/mt6359p/registers.h>
#include <linux/sizes.h>

#define RMX_PWRAP_WACS_EN	0x090
#define RMX_PWRAP_INIT_DONE	0x094
#define RMX_PWRAP_WACS_CMD	0xc20
#define RMX_PWRAP_WACS_DATA	0xc24
#define RMX_PWRAP_WACS_CLEAR	0xc28
#define RMX_PWRAP_WACS_READY	BIT(21)
#define RMX_PWRAP_WACS_STATE	GENMASK(18, 16)
#define RMX_PWRAP_WACS_WAIT_VALID 6
#define RMX_PWRAP_DEW_READ_TEST	0x040e
#define RMX_PWRAP_DEW_TEST_VALUE 0x5aa5

static bool rmx_usb_handoff_matches __initdata;

static int __init rmx_pmic_read(void __iomem *base, u16 address, u16 *result)
{
	u32 state;
	int err;

	err = readl_poll_timeout(base + RMX_PWRAP_WACS_DATA, state,
				FIELD_GET(RMX_PWRAP_WACS_STATE, state) == 0,
				10, 1000);
	if (err)
		return err;
	if (!(state & RMX_PWRAP_WACS_READY))
		return -ENODEV;

	/* Command bit 31 is clear: ask for one 16-bit read. */
	writel((u32)(address >> 1) << 16, base + RMX_PWRAP_WACS_CMD);
	err = readl_poll_timeout(base + RMX_PWRAP_WACS_DATA, state,
				FIELD_GET(RMX_PWRAP_WACS_STATE, state) == RMX_PWRAP_WACS_WAIT_VALID,
				10, 1000);
	if (err)
		return err;

	*result = state & 0xffff;
	writel(1, base + RMX_PWRAP_WACS_CLEAR);
	return 0;
}

static void __init rmx_pmic_readout(void __iomem *base)
{
	u16 test, chip, vusb, va09;
	bool is_mt6359p;
	int err;

	if (!(readl(base + RMX_PWRAP_WACS_EN) & BIT(0)) ||
	    !(readl(base + RMX_PWRAP_INIT_DONE) & BIT(0))) {
		pr_info("rmx-usb-power: PMIC WACS2 was not initialized\n");
		return;
	}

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
	is_mt6359p = chip >= MT6359P_CHIP_VER;
	err = rmx_pmic_read(base, is_mt6359p ? MT6359P_DA_VUSB_B_EN_ADDR :
					       MT6359_DA_VUSB_B_EN_ADDR, &vusb);
	if (!err)
		err = rmx_pmic_read(base, is_mt6359p ? MT6359P_DA_VA09_B_EN_ADDR :
						       MT6359_DA_VA09_B_EN_ADDR, &va09);
	if (err)
		pr_info("rmx-usb-power: PMIC observation failed: %d\n", err);
	else
		pr_info("rmx-usb-power: MT6359 cid=0x%04x vusb-enable=%u va09-enable=%u\n",
			chip, !!(vusb & BIT(0)), !!(va09 & BIT(0)));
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
