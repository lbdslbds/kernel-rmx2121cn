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
static bool rmx_usb_port_matches __initdata;
#ifdef RMX_USB_DEVICE
/* Checked by the built-in MTU3 probe after the subsys initcall. */
bool rmx_mtu3_allowed __ro_after_init;
#endif

/* OEM mtu3_hw_regs.h and phy-mtk-mt6885.c (port 0, PHY v2).
 * Only sample configuration, capability and status registers. Leave the
 * interrupt, FIFO, reset, DMA and cable role controls alone.
 */
static void __init rmx_usb_port_readout(void)
{
	void __iomem *ippc, *phy, *mac;
	u32 reset, dev, sts1, sts2, u2, id, sub, cap, otg, dev_rst;
	struct rmx_snapshot s = { };
	const u32 clocks = BIT(10) | BIT(8) | BIT(0);

	pr_info("rmx-usb-port: sampling IPPC\n");
	ippc = ioremap(0x11203e00, 0x100);
	if (!ippc)
		return;
	id = readl(ippc + 0xa0);
	sub = readl(ippc + 0xa4);
	cap = readl(ippc + 0x28);
	reset = readl(ippc);
	dev = readl(ippc + 0x08);
	sts1 = readl(ippc + 0x10);
	sts2 = readl(ippc + 0x14);
	otg = readl(ippc + 0x18);
	u2 = readl(ippc + 0x50);
	dev_rst = readl(ippc + 0x98);
	iounmap(ippc);
	pr_info("rmx-usb-port: id=%#x sub=%#x cap=%#x reset=%#x dev=%#x dev_rst=%#x\n",
		id, sub, cap, reset, dev, dev_rst);
	pr_info("rmx-usb-port: sts1=%#x sts2=%#x otg=%#x u2=%#x\n",
		sts1, sts2, otg, u2);
	/* The shipping mtu3_phone driver reads this exact IP revision. */
	if (id != 0x20180724 || sts1 == ~0U || sts2 == ~0U)
		return;
	s.id = id;
	s.sub = sub;
	s.cap = cap;
	s.reset = reset;
	s.dev = dev;
	s.dev_rst = dev_rst;
	s.sts1 = sts1;
	s.sts2 = sts2;
	s.otg = otg;
	s.u2 = u2;

	/* Port 0 has USB2 common registers at +0x300 and PHYA at +0xb00. */
	pr_info("rmx-usb-port: sampling PHY\n");
	phy = ioremap(0x11e40000, SZ_4K);
	if (!phy)
		return;
	s.acr1 = readl(phy + 0x304);
	s.acr5 = readl(phy + 0x314);
	s.acr6 = readl(phy + 0x318);
	s.dtm0 = readl(phy + 0x368);
	s.dtm1 = readl(phy + 0x36c);
	s.phya1 = readl(phy + 0xb04);
	pr_info("rmx-usb-port: acr1=%#x acr5=%#x acr6=%#x dtm0=%#x dtm1=%#x phya1=%#x\n",
		s.acr1, s.acr5, s.acr6, s.dtm0, s.dtm1, s.phya1);
	iounmap(phy);

	/* The device register bank may be inaccessible while asleep, in
	 * host mode, in reset, or with the device / port powered down.
	 */
	if (((reset | dev | dev_rst) & BIT(0)) || (u2 & GENMASK(2, 0)) ||
	    (sts1 & BIT(30)) || (sts1 & clocks) != clocks || !(sts2 & BIT(0))) {
		pr_info("rmx-usb-port: MAC skipped due to port, power or reset state\n");
		rmx_log_snapshot(&s);
		return;
	}
	pr_info("rmx-usb-port: sampling device MAC\n");
	mac = ioremap(0x11201000, 0x2500);
	if (!mac)
		return;
	s.epinfo = readl(mac + 0xc10);
	s.power = readl(mac + 0x2404);
	s.devctl = readl(mac + 0x240c);
	s.mac_present = 1;
	pr_info("rmx-usb-port: epinfo=%#x power=%#x devctl=%#x\n",
		s.epinfo, s.power, s.devctl);
	iounmap(mac);
	rmx_log_snapshot(&s);
#ifdef RMX_USB_DEVICE
	/* The preceding path checked both clock gates, PMIF, live rails,
	 * IP identity, device role, resets and PLL. Require a cabled USB2
	 * handoff with analog power present and no existing pull-up.
	 */
	rmx_mtu3_allowed = (otg & BIT(9)) && (s.phya1 & BIT(29)) &&
		!(s.dtm0 & GENMASK(31, 30)) && !(s.acr6 & BIT(23)) &&
		s.epinfo == 0x808 && !(s.power & BIT(6));
	pr_info("RMX_UDC: firmware handoff allowed=%u\n", rmx_mtu3_allowed);
#endif
}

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

#ifdef RMX_UFS_OBSERVE
#include "rmx2121-ufs-handoff-readout.h"
#endif

static void __init rmx_pmic_readout(void __iomem *base, bool clocks_on)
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
	if (rmx_usb_port_matches && clocks_on && chip == 0x5930 &&
	    (vusb & va09 & BIT(0)))
		rmx_usb_port_readout();
	else
		pr_info("rmx-usb-port: skipped, check board, clocks, chip and rail monitors\n");
#ifdef RMX_UFS_OBSERVE
	/* Do not change USB admission or hold PMIF beyond this initcall. */
	rmx_ufs_snapshot(base, chip);
#endif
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
		rmx_pmic_readout(pwrap, !(usb_gates & (BIT(1) | BIT(31))));
		iounmap(pwrap);
	}
	return 0;
}
#ifdef RMX_USB_DEVICE
subsys_initcall(rmx_usb_power_readout);
#else
late_initcall(rmx_usb_power_readout);
#endif
