/* SPDX-License-Identifier: GPL-2.0-only */
/* Opt-in snapshot only. Never map UFSHCI, the M-PHY or any storage medium. */
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include "rmx2121-ufs-handoff-policy.h"

static struct rmx_ufs_sample rmx_ufs_boot __initdata;
static char rmx_ufs_line[64] __ro_after_init;

static bool __init rmx_ufs_clocks(void *ctx, u32 *cg2, u32 *cg3, u32 *cfg12)
{
	void __iomem *infra = ioremap(0x10001000, SZ_4K);
	void __iomem *top;

	if (!infra)
		return false;
	*cg2 = readl(infra + 0xac);
	*cg3 = readl(infra + 0xc8);
	iounmap(infra);

	top = ioremap(0x10000000, SZ_4K);
	if (!top)
		return false;
	*cfg12 = readl(top + 0xd0);
	iounmap(top);
	return true;
}

struct rmx_ufs_pmif {
	void __iomem *base;
};

static bool __init rmx_ufs_monitor(void *ctx, unsigned int index, u16 *value)
{
	struct rmx_ufs_pmif *bus = ctx;
	const u16 regs[] = {
		MT6359P_DA_VEMC_B_EN_ADDR, MT6359P_DA_VUFS_B_EN_ADDR,
		MT6359P_DA_VA12_B_EN_ADDR, MT6359P_DA_VA09_B_EN_ADDR,
	};

	return index < ARRAY_SIZE(regs) && !rmx_pmic_read(bus->base, regs[index], value);
}

static void __init rmx_ufs_snapshot(void __iomem *base, u16 chip)
{
	struct rmx_ufs_pmif bus = { .base = base };
	const struct rmx_ufs_io io = {
		.ctx = &bus, .clocks = rmx_ufs_clocks, .monitor = rmx_ufs_monitor,
	};

	rmx_ufs_boot = rmx_ufs_collect(rmx_ufs_fdt_ok, rmx_mtu3_allowed, chip, &io);
}

static ssize_t rmx_ufs_handoff_show(struct kobject *kobj, struct kobj_attribute *attr,
				    char *buf)
{
	return sysfs_emit(buf, "%s\n", rmx_ufs_line);
}
static struct kobj_attribute rmx_ufs_attribute = __ATTR_RO(rmx_ufs_handoff);

static int __init rmx_ufs_publish(void)
{
	char data[33];
	u32 crc;
	int i;

	scnprintf(data, sizeof(data), "%08x%08x%08x%08x", rmx_ufs_boot.state,
		  rmx_ufs_boot.gated, rmx_ufs_boot.mux, rmx_ufs_boot.rails);
	crc = crc32_le(~0U, (const u8 *)data, 32) ^ ~0U;
	scnprintf(rmx_ufs_line, sizeof(rmx_ufs_line), "RMXUFS1:%s:%08x", data, crc);
	for (i = 0; i < 31; i++)
		pr_info("%s:%02d%*s.\n", rmx_ufs_line, i, i % 17, "");
	return sysfs_create_file(kernel_kobj, &rmx_ufs_attribute.attr);
}
late_initcall(rmx_ufs_publish);
