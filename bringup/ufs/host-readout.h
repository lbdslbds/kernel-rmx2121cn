/* SPDX-License-Identifier: GPL-2.0-only */
/* Included only by the opt-in, storage-disabled MT6885 HCI observer. */
#include "rmx2121-ufs-host-policy.h"

struct rmx_hci_context {
	void __iomem *pmif;
	void __iomem *host;
};

static struct rmx_hci_sample rmx_hci_boot __initdata;
static char rmx_hci_line[128] __ro_after_init;

static bool __init rmx_hci_supply(void *data, u32 *flags)
{
	struct rmx_hci_context *ctx = data;
	void __iomem *pll;
	u32 con0, con3;
	u16 ext;

	/* OEM mt6885 upmu_hw.h: DA_EXT_PMIC_EN1 is STRUP_CON5[8].
	 * A digital indication cannot establish the voltage at the device.
	 */
	if (rmx_pmic_read(ctx->pmif, 0x0a20, &ext) || ext == 0xffff)
		return false;
	pll = ioremap(0x1000c000, 0xe00);
	if (!pll)
		return false;
	con0 = readl(pll + 0x350);
	con3 = readl(pll + 0x35c);
	iounmap(pll);
	if (con0 == ~0U || con3 == ~0U)
		return false;
	*flags = ((ext >> 8) & 1) | ((con0 & 1) << 1) | ((con3 & 3) << 2);
	return true;
}

static bool __init rmx_hci_map(void *data)
{
	struct rmx_hci_context *ctx = data;

	ctx->host = ioremap(0x11270000, SZ_4K);
	return ctx->host != NULL;
}

static void __init rmx_hci_unmap(void *data)
{
	struct rmx_hci_context *ctx = data;

	iounmap(ctx->host);
	ctx->host = NULL;
}

static u32 __init rmx_hci_read(void *data, u32 offset)
{
	struct rmx_hci_context *ctx = data;

	switch (offset) {
	case 0x00: case 0x08: case 0x30: case 0x34: case 0x144:
	case 0x58: case 0x78: case 0x60: case 0x80:
		return readl(ctx->host + offset);
	default:
		return ~0U;
	}
}

static void __init rmx_hci_snapshot(void __iomem *base, const struct rmx_ufs_sample *sample)
{
	struct rmx_hci_context ctx = { .pmif = base };
	const struct rmx_hci_io io = {
		.ctx = &ctx, .supply = rmx_hci_supply, .map = rmx_hci_map,
		.read = rmx_hci_read, .unmap = rmx_hci_unmap,
	};

	rmx_hci_boot = rmx_hci_collect(sample, &io);
}

static ssize_t rmx_ufs_host_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s\n", rmx_hci_line);
}
static struct kobj_attribute rmx_hci_attribute = __ATTR_RO(rmx_ufs_host);

static int __init rmx_hci_publish(void)
{
	char data[(RMX_HCI_N + 2) * 8 + 1];
	int i, len;
	u32 crc;

	len = scnprintf(data, sizeof(data), "%08x%08x", rmx_hci_boot.state, rmx_hci_boot.supply);
	for (i = 0; i < RMX_HCI_N; i++)
		len += scnprintf(data + len, sizeof(data) - len, "%08x", rmx_hci_boot.values[i]);
	crc = crc32_le(~0U, (const u8 *)data, len) ^ ~0U;
	scnprintf(rmx_hci_line, sizeof(rmx_hci_line), "RMXHCI1:%s:%08x", data, crc);
	for (i = 0; i < 31; i++)
		pr_info("%s:%02d%*s.\n", rmx_hci_line, i, i % 17, "");
	return sysfs_create_file(kernel_kobj, &rmx_hci_attribute.attr);
}
late_initcall(rmx_hci_publish);
