/* SPDX-License-Identifier: GPL-2.0-only */
/* Only the measured board setup code can authorize registration. All
 * __initdata is consumed before init memory is freed. No media I/O here.
 */
#include <linux/fwnode.h>
#include <linux/of.h>
#include <linux/property.h>
extern int __init rmx_ro_register(u32 cap);
#ifdef CONFIG_RMX_UFS_COLD
#include "boot-origin.h"
#include "boot-port.h"
#include <linux/delay.h>
extern int __init rmx_cold_bind(u32 gates, u32 mux, u32 rails, u32 state, u32 supply,
				u32 ce, u32 cs, u32 ref, u32 running);

static unsigned int rmx_origin_code __ro_after_init;

static void __init rmx_capture_origin(const void *tree)
{
	int chosen = fdt_path_offset(tree, "/chosen"), len = 0;
	const char *args;

	if (chosen < 0)
		return;
	args = fdt_getprop(tree, chosen, "bootargs", &len);
	rmx_origin_code = rmx_origin_parse(args, len);
	pr_info("RMXORIGIN1 reason=%u\n", rmx_origin_code);
}

static ssize_t rmx_origin_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "RMXORIGIN1 reason=%u\n", rmx_origin_code);
}
static struct kobj_attribute rmx_origin_attr = __ATTR_RO(rmx_origin);

/* A disconnected or unrecognised USB block must never grant UFS access.
 * Use the original, live-device admission unchanged when available.
 */
static u32 rmx_port_path __ro_after_init;
static u32 rmx_port_reads __ro_after_init;
static bool rmx_port_reset_seen __initdata;
static u32 rmx_port_sts1, rmx_port_sts2, rmx_port_u2, rmx_port_otg;
static u32 rmx_port_epinfo, rmx_port_power, rmx_port_ready;

static void __init rmx_port_note(const char *name, u32 value)
{
	char data[26];
	u32 crc;
	int i;

	scnprintf(data, sizeof(data), "%-16s:%08x", name, value);
	crc = crc32_le(~0U, (const u8 *)data, 25) ^ ~0U;
	for (i = 0; i < 31; i++)
		pr_info("RMXDEV1:%s:%08x:%02d%*s.\n", data, crc, i, i % 17, "");
}

static void __init rmx_port_observe(const struct rmx_snapshot *s)
{
	const u32 v[] = {
		s->mac_present, s->id, s->sub, s->cap, s->reset, s->dev, s->dev_rst,
		s->sts1, s->sts2, s->otg, s->u2, s->acr1, s->acr5, s->acr6,
		s->dtm0, s->dtm1, s->phya1,
	};

	rmx_port_reset_seen = rmx_port_parked(v, ARRAY_SIZE(v));
}

/* Called during the single-owner PMIF readout only. The skipped MAC path
 * already required the measured FDT, USB and PMIF clocks, DEW test, chip
 * identity and both rail monitors. No USB or PMIC configuration writes here.
 */
static void __init rmx_port_admit(void __iomem *base, u16 chip)
{
	u32 consecutive = 0;
	u16 cable, va09, vusb, test;
	int status;

	rmx_port_note("fdt-origin", rmx_origin_code);
	if (rmx_mtu3_allowed) {
		rmx_port_path = 1;
		return;
	}
	rmx_port_note("port-parked", rmx_port_reset_seen);
	if (!rmx_port_reset_seen || !rmx_ufs_fdt_ok || chip != 0x5930)
		return;
	while (rmx_port_reads < RMX_PORT_TRIES) {
		if (rmx_port_reads)
			msleep(40);
		rmx_port_reads++;
		if (rmx_pmic_read(base, 0x0a88, &cable))
			return;
		status = rmx_port_cable(cable, &consecutive);
		if (status < 0)
			return;
		if (status)
			break;
	}
	rmx_port_note("port-chrdet", consecutive);
	if (consecutive != 2 ||
	    rmx_pmic_read(base, RMX_PWRAP_DEW_READ_TEST, &test) ||
	    test != RMX_PWRAP_DEW_TEST_VALUE ||
	    rmx_pmic_read(base, MT6359P_DA_VUSB_B_EN_ADDR, &vusb) ||
	    rmx_pmic_read(base, MT6359P_DA_VA09_B_EN_ADDR, &va09) ||
	    vusb == 0xffff || va09 == 0xffff || !(vusb & va09 & 1))
		return;
	rmx_port_path = 2;
	rmx_mtu3_allowed = true;
}

/* MTU3 has performed its normal device enable and clock polls. Recheck the
 * IPPC conditions before the first access to the previously sleeping MAC.
 * No __init pointers are retained in the built-in driver.
 */
int rmx_port_check(void __iomem *ippc, void __iomem *mac);
int rmx_port_check(void __iomem *ippc, void __iomem *mac)
{
	if (!rmx_mtu3_allowed)
		return -ENODEV;
	if (rmx_port_path == 1)
		return 0;
	if (rmx_port_path != 2 || rmx_port_ready)
		return -ENODEV;
	rmx_port_sts1 = readl(ippc + 0x10);
	rmx_port_sts2 = readl(ippc + 0x14);
	rmx_port_u2 = readl(ippc + 0x50);
	rmx_port_otg = readl(ippc + 0x18);
	if (!rmx_port_awake(readl(ippc), readl(ippc + 0x08), readl(ippc + 0x98),
			    rmx_port_u2, rmx_port_sts1, rmx_port_sts2))
		return -ENODEV;
	rmx_port_epinfo = readl(mac + 0xc10);
	rmx_port_power = readl(mac + 0x2404);
	if (!rmx_port_endpoints(rmx_port_epinfo, rmx_port_power))
		return -ENODEV;
	rmx_port_ready = 1;
	return 0;
}

static ssize_t rmx_port_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "RMXPORT1 path=%u samples=%u ready=%u sts1=%x sts2=%x u2=%x otg=%x epinfo=%x power=%x\n",
			  rmx_port_path, rmx_port_reads, rmx_port_ready, rmx_port_sts1,
			  rmx_port_sts2, rmx_port_u2, rmx_port_otg, rmx_port_epinfo, rmx_port_power);
}
static struct kobj_attribute rmx_port_attr = __ATTR_RO(rmx_port);

static int __init rmx_publish_origin(void)
{
	if (sysfs_create_file(kernel_kobj, &rmx_port_attr.attr))
		return -ENODEV;
	return sysfs_create_file(kernel_kobj, &rmx_origin_attr.attr);
}
late_initcall(rmx_publish_origin);
#endif

/* This minimal kernel does not instantiate the PMIC's regulator children.
 * A phandle to the unpopulated VEMC leaf otherwise permanently defers probe.
 * Report just that absent supplier after validating the fixed rail and the
 * measured handoff. Keep all power checks, clock device links and DT intact.
 */
static int __init rmx_ro_fixed_vcc(void)
{
	struct device_node *host, *vcc, *expected;
	int err = -ENODEV;

	BUILD_BUG_ON(IS_ENABLED(CONFIG_MMC) || IS_ENABLED(CONFIG_MODULES));
	host = of_find_node_by_path("/ufshci@11270000");
	if (!host)
		return err;
	vcc = of_parse_phandle(host, "vcc-supply", 0);
	expected = of_find_node_by_path("/pwrap@10026000/mt6359-pmic/mt6359regulator/ldo_vemc");
	if (of_property_read_bool(host, "vcc-fixed-regulator") &&
	    vcc && vcc == expected && !of_get_child_count(vcc) &&
	    of_device_is_available(vcc) && !of_fwnode_handle(vcc)->dev) {
		fw_devlink_purge_absent_suppliers(of_fwnode_handle(vcc));
		err = 0;
	}
	of_node_put(expected);
	of_node_put(vcc);
	of_node_put(host);
	return err;
}

static int __init rmx_ro_admit(void)
{
	const u32 *v = rmx_hci_boot.values;

	if (!rmx_ufs_fdt_ok || !rmx_mtu3_allowed || rmx_ufs_boot.state != RMX_UFS_SAMPLED)
		return -ENODEV;
#ifdef CONFIG_RMX_UFS_COLD
	if (rmx_port_path != 1 && !(rmx_port_path == 2 && rmx_port_ready))
		return -ENODEV;
	/* Only these two states skipped the HCI window completely. Reject
	 * unstable or failed reads, even if a later retry might succeed.
	 */
	if (rmx_hci_boot.state != RMX_HCI_PREREQ && rmx_hci_boot.state != RMX_HCI_POWER_OFF)
#endif
		if (rmx_hci_boot.state != RMX_HCI_SAMPLED || rmx_hci_boot.supply != 7 ||
		    v[RMX_HCI_CAP] != 0x3587071f || v[RMX_HCI_VER] != 0x200 ||
		    v[RMX_HCI_TR_DB] || v[RMX_HCI_TM_DB])
			return -ENODEV;
#ifdef CONFIG_RMX_UFS_MTK_PM
	/* Both an idle boot link and an inactive HCI are possible. Reject a
	 * partial transition. The live survey repeats all checks before I/O.
	 */
	if (v[RMX_HCI_HCE] > 1 || (v[RMX_HCI_HCS] & ~0x10fU) ||
	    (v[RMX_HCI_REF] != 3 && v[RMX_HCI_REF] != 0) ||
	    v[RMX_HCI_TR_RS] != v[RMX_HCI_TM_RS] || v[RMX_HCI_TR_RS] > 1 ||
	    (v[RMX_HCI_TR_RS] && (v[RMX_HCI_HCE] != 1 ||
	     (v[RMX_HCI_HCS] & 15) != 15 || v[RMX_HCI_REF] != 3)) ||
	    (!v[RMX_HCI_HCE] && (v[RMX_HCI_HCS] & 1)))
		return -ENODEV;
#else
	if (v[RMX_HCI_HCE] != 1 || (v[RMX_HCI_HCS] & 63) != 15 ||
	    v[RMX_HCI_REF] != 3 || v[RMX_HCI_TR_RS] != 1 || v[RMX_HCI_TM_RS] != 1)
		return -ENODEV;
#endif
	if (rmx_ro_fixed_vcc())
		return -ENODEV;
#ifdef CONFIG_RMX_UFS_COLD
	if (!(rmx_ufs_boot.rails & 8) ||
	    rmx_cold_bind(rmx_ufs_boot.gated, rmx_ufs_boot.mux, rmx_ufs_boot.rails,
			  rmx_hci_boot.state, rmx_hci_boot.supply, v[RMX_HCI_HCE],
			  v[RMX_HCI_HCS], v[RMX_HCI_REF], v[RMX_HCI_TR_RS]))
		return -ENODEV;
	/* Expected identity only. Both live samples and ACK must match. */
	return rmx_ro_register(0x3587071f);
#else
	return rmx_ro_register(v[RMX_HCI_CAP]);
#endif
}
late_initcall_sync(rmx_ro_admit);
