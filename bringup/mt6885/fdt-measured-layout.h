/* SPDX-License-Identifier: GPL-2.0-only */
/* Included in arm64 setup.c only by the separate RMX2121 diagnostic build. */
#include <linux/libfdt.h>
#include <linux/sizes.h>

struct rmx_property {
	const char *name;
	const u8 *data;
	int length;
};

struct rmx_region {
	const char *name;
	const struct rmx_property *props;
	int props_count;
	u64 measured_base;
	u64 measured_size;
	const char *status_override;
};

#include "rmx2121-layout-data.h"
#if RMX_LAYOUT_USB_POWER_PROBE || (RMX_LAYOUT_QEMU && RMX_MIRROR_CONSOLE)
#include "rmx2121-usb-snapshot.h"
#endif
#if RMX_LAYOUT_USB_POWER_PROBE
#ifdef RMX_UFS_OBSERVE
static bool rmx_ufs_fdt_ok __initdata;
#endif
#include "rmx2121-usb-power-readout.h"
#endif

static const char rmx_bootargs[] __initconst =
#if RMX_LAYOUT_QEMU
	"console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init loglevel=7 panic=-1";
#elif defined(RMX_USB_DEVICE)
	/* Allow the short, bounded batches of CRC-protected PID 1 milestones. */
	"rdinit=/init loglevel=7 panic=10 printk.devkmsg=on";
#else
	/* Leave time for the host to observe a bounded diagnostic and restore. */
	"rdinit=/init loglevel=7 panic=10";
#endif
static unsigned long rmx_tree_buffer[SZ_512K / sizeof(unsigned long)] __aligned(8);

static bool __init rmx_property_matches(const void *fdt, int offset,
				       const char *name, const void *value, int size)
{
	int len;
	const void *prop = fdt_getprop(fdt, offset, name, &len);

	return prop && len == size && (!size || !memcmp(prop, value, size));
}

#if RMX_LAYOUT_USB_POWER_PROBE
static bool __init rmx_match_usb_port(const void *fdt)
{
	const fdt64_t mac_reg[] = { cpu_to_fdt64(0x11201000), cpu_to_fdt64(0x3000),
				    cpu_to_fdt64(0x11203e00), cpu_to_fdt64(0x100) };
	const fdt64_t phy_reg[] = { cpu_to_fdt64(0x11e40000), cpu_to_fdt64(0x10000),
				    cpu_to_fdt64(0x11203e00), cpu_to_fdt64(0x100) };
	const char mac_compat[] = "mediatek,mt6885-mtu3";
	const char phy_compat[] = "mediatek,mt6885-phy";
	int mac = fdt_path_offset(fdt, "/mtu3_0@11200000");
	int phy = fdt_path_offset(fdt, "/usb0phy@11e40000");
	fdt32_t port[2];
	u32 phandle;

	if (mac < 0 || phy < 0)
		return false;
	phandle = fdt_get_phandle(fdt, phy);
	port[0] = cpu_to_fdt32(phandle);
	port[1] = cpu_to_fdt32(0);
	return phandle && phandle != ~0U &&
	       rmx_property_matches(fdt, mac, "phys", port, sizeof(port)) &&
	       rmx_property_matches(fdt, mac, "compatible", mac_compat, sizeof(mac_compat)) &&
	       rmx_property_matches(fdt, phy, "compatible", phy_compat, sizeof(phy_compat)) &&
	       rmx_property_matches(fdt, mac, "reg", mac_reg, sizeof(mac_reg)) &&
	       rmx_property_matches(fdt, phy, "reg", phy_reg, sizeof(phy_reg)) &&
	       rmx_property_matches(fdt, mac, "reg-names", "mac\0ippc", sizeof("mac\0ippc")) &&
	       rmx_property_matches(fdt, phy, "reg-names", "sif_base\0ippc", sizeof("sif_base\0ippc"));
}

static bool __init rmx_match_usb_power_nodes(const void *fdt)
{
	const fdt64_t infra_reg[] = { cpu_to_fdt64(0x10001000), cpu_to_fdt64(SZ_4K) };
	const fdt64_t pwrap_reg[] = { cpu_to_fdt64(0x10026000), cpu_to_fdt64(SZ_4K),
				     cpu_to_fdt64(0x10028000), cpu_to_fdt64(SZ_4K) };
	const char infra_compat[] = "mediatek,infracfg_ao\0syscon";
	const char pwrap_compat[] = "mediatek,mt6885-pwrap";
	const char pmic_compat[] = "mediatek,mt6359-pmic";
	int infra = fdt_path_offset(fdt, "/infracfg_ao@10001000");
	int pwrap = fdt_path_offset(fdt, "/pwrap@10026000");
	int pmic = fdt_path_offset(fdt, "/pwrap@10026000/mt6359-pmic");

	return infra >= 0 && pwrap >= 0 && pmic >= 0 &&
	       rmx_property_matches(fdt, infra, "reg", infra_reg, sizeof(infra_reg)) &&
	       rmx_property_matches(fdt, infra, "compatible", infra_compat, sizeof(infra_compat)) &&
	       rmx_property_matches(fdt, pwrap, "reg", pwrap_reg, sizeof(pwrap_reg)) &&
	       rmx_property_matches(fdt, pwrap, "compatible", pwrap_compat, sizeof(pwrap_compat)) &&
	       rmx_property_matches(fdt, pmic, "compatible", pmic_compat, sizeof(pmic_compat));
}
#ifdef RMX_USB_DEVICE
#include "rmx2121-usb-device-fdt.h"
#ifdef RMX_UFS_OBSERVE
#include "rmx2121-ufs-handoff-fdt.h"
#endif
#endif
#endif

static bool __init rmx_match_region(const void *fdt, int node,
				   const struct rmx_region *region)
{
	int i, j, len;

	for (i = 0; i < region->props_count; i++) {
		const struct rmx_property *p = &region->props[i];

		if (!rmx_property_matches(fdt, node, p->name, p->data, p->length))
			return false;
	}

	/* Reject a new known attribute as well as a changed value. */
	for (i = 0; i < ARRAY_SIZE(rmx_checked_props); i++) {
		const char *name = rmx_checked_props[i];

		if (!fdt_getprop(fdt, node, name, &len))
			continue;
		for (j = 0; j < region->props_count; j++)
			if (!strcmp(name, region->props[j].name))
				break;
		if (j == region->props_count)
			return false;
	}
	return true;
}

static int __init rmx_validate_fdt(const void *fdt, phys_addr_t phys)
{
	const fdt64_t memory[] = { cpu_to_fdt64(RMX_LAYOUT_RAM_START),
				   cpu_to_fdt64(RMX_LAYOUT_RAM_BYTES) };
	fdt32_t two = cpu_to_fdt32(2);
	int rm, memory_node, chosen, node, count = 0, i;
#if !RMX_LAYOUT_QEMU
	int len;
	const void *initrd_start, *initrd_end;
	u64 rd_start, rd_end;
#endif

	if (!fdt || fdt_check_header(fdt) || fdt_num_mem_rsv(fdt) != 0)
		return -EINVAL;
#if RMX_LAYOUT_QEMU
	if (!rmx_property_matches(fdt, 0, RMX_LAYOUT_TEST_PROP,
				  RMX_LAYOUT_TEST_VALUE, sizeof(RMX_LAYOUT_TEST_VALUE)))
		return -ENODEV;
	memory_node = fdt_path_offset(fdt, "/memory@40000000");
#else
	if (phys != RMX_LAYOUT_FDT_PHYS || fdt_totalsize(fdt) > RMX_LAYOUT_FDT_MAX ||
	    !rmx_property_matches(fdt, 0, "compatible", "mediatek,MT6885", sizeof("mediatek,MT6885")))
		return -ENODEV;
	memory_node = fdt_path_offset(fdt, "/memory");
#endif
	if (memory_node < 0 || !rmx_property_matches(fdt, memory_node, "reg", memory, sizeof(memory)))
		return -EINVAL;
	rm = fdt_path_offset(fdt, "/reserved-memory");
	chosen = fdt_path_offset(fdt, "/chosen");
	if (rm < 0 || chosen < 0 ||
	    !rmx_property_matches(fdt, rm, "#address-cells", &two, sizeof(two)) ||
	    !rmx_property_matches(fdt, rm, "#size-cells", &two, sizeof(two)) ||
	    !rmx_property_matches(fdt, rm, "ranges", NULL, 0))
		return -EINVAL;
#if !RMX_LAYOUT_QEMU
	initrd_start = fdt_getprop(fdt, chosen, "linux,initrd-start", &len);
	if (!initrd_start || (len != 4 && len != 8))
		return -EINVAL;
	rd_start = len == 4 ? fdt32_ld(initrd_start) : fdt64_ld(initrd_start);
	initrd_end = fdt_getprop(fdt, chosen, "linux,initrd-end", &len);
	if (!initrd_end || (len != 4 && len != 8))
		return -EINVAL;
	rd_end = len == 4 ? fdt32_ld(initrd_end) : fdt64_ld(initrd_end);
	if (rd_start != RMX_LAYOUT_INITRD_START || rd_end <= rd_start || rd_end > RMX_LAYOUT_INITRD_MAX)
		return -EINVAL;
#endif
	fdt_for_each_subnode(node, fdt, rm)
		count++;
	if (count != ARRAY_SIZE(rmx_regions))
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(rmx_regions); i++) {
		const struct rmx_region *entry = &rmx_regions[i];

		node = fdt_subnode_offset(fdt, rm, entry->name);
		if (node < 0 || !rmx_match_region(fdt, node, entry))
			return -EINVAL;
	}
	return 0;
}

static int __init rmx_add_console(void *fdt)
{
	/* Split the old no-map pstore node into three disjoint no-map ranges. */
	fdt64_t cells[2];
	const u64 bytes = RMX_LAYOUT_CONSOLE_BYTES * (1 + RMX_MIRROR_CONSOLE);
	const u64 end = RMX_LAYOUT_CONSOLE_START + bytes;
	int node, rm, result;

	rm = fdt_path_offset(fdt, "/reserved-memory");
	if (rm < 0)
		return rm;
	node = fdt_subnode_offset(fdt, rm, "mblock-16-pstore");
	if (node < 0)
		return node;

	cells[0] = cpu_to_fdt64(RMX_LAYOUT_PSTORE_START);
	cells[1] = cpu_to_fdt64(RMX_LAYOUT_CONSOLE_START - RMX_LAYOUT_PSTORE_START);
	result = fdt_setprop(fdt, node, "reg", cells, sizeof(cells));
	if (result)
		return result;

	node = fdt_add_subnode(fdt, rm, RMX_MIRROR_CONSOLE ?
			       "pstore-tail@4d0df000" : "pstore-tail@4d09f000");
	if (node < 0)
		return node;
	cells[0] = cpu_to_fdt64(end);
	cells[1] = cpu_to_fdt64(RMX_LAYOUT_PSTORE_START + RMX_LAYOUT_PSTORE_BYTES - end);
	result = fdt_setprop(fdt, node, "no-map", NULL, 0);
	if (!result)
		result = fdt_setprop(fdt, node, "reg", cells, sizeof(cells));
	if (result)
		return result;

	node = fdt_add_subnode(fdt, rm, "ramoops@4d05f000");
	if (node < 0)
		return node;
	cells[0] = cpu_to_fdt64(RMX_LAYOUT_CONSOLE_START);
	cells[1] = cpu_to_fdt64(bytes);
	result = fdt_setprop(fdt, node, "no-map", NULL, 0);
	if (!result)
		result = fdt_setprop(fdt, node, "reg", cells, sizeof(cells));
	if (!result)
		result = fdt_setprop_string(fdt, node, "compatible", "ramoops");
	if (!result)
		result = fdt_setprop_u32(fdt, node, "console-size", RMX_LAYOUT_CONSOLE_BYTES);
	if (!result && RMX_MIRROR_CONSOLE)
		result = fdt_setprop(fdt, node, "realme,mirror-oem-console", NULL, 0);
	return result;
}

static int __init rmx_transform_fdt(void *fdt)
{
	int rm, chosen, result, i;

	rm = fdt_path_offset(fdt, "/reserved-memory");
	if (rm < 0)
		return rm;
	for (i = 0; i < ARRAY_SIZE(rmx_regions); i++) {
		const struct rmx_region *entry = &rmx_regions[i];
		fdt64_t cells[2];
		int node;

		if (!entry->measured_size)
			continue;
		node = fdt_subnode_offset(fdt, rm, entry->name);
		if (node < 0)
			return node;
		cells[0] = cpu_to_fdt64(entry->measured_base);
		cells[1] = cpu_to_fdt64(entry->measured_size);
		result = fdt_delprop(fdt, node, "size");
		if (!result)
			result = fdt_delprop(fdt, node, "alignment");
		if (!result)
			result = fdt_delprop(fdt, node, "alloc-ranges");
		if (!result)
			result = fdt_setprop(fdt, node, "reg", cells, sizeof(cells));
		if (!result && entry->status_override)
			result = fdt_setprop_string(fdt, node, "status", entry->status_override);
		if (result)
			return result;
	}
	result = rmx_add_console(fdt);
	if (result)
		return result;
#ifdef RMX_USB_DEVICE
	result = rmx_device_tree_usb(fdt);
	if (result)
		return result;
#endif
	chosen = fdt_path_offset(fdt, "/chosen");
	if (chosen < 0)
		return chosen;
	return fdt_setprop_string(fdt, chosen, "bootargs", rmx_bootargs);
}

static int __init rmx_prepare_boot_fdt(const void *fdt, phys_addr_t phys)
{
	int result;

	result = rmx_validate_fdt(fdt, phys);
	if (result)
		return result;
	/* The copy lives in Image memory and is reserved with the rest of Image. */
	result = fdt_open_into(fdt, rmx_tree_buffer, sizeof(rmx_tree_buffer));
	if (result)
		return result;
	result = rmx_transform_fdt(rmx_tree_buffer);
	if (result)
		return result;
	result = fdt_pack(rmx_tree_buffer);
	if (!result) {
#if RMX_LAYOUT_USB_POWER_PROBE
		rmx_usb_handoff_matches = rmx_match_usb_power_nodes(rmx_tree_buffer);
		rmx_usb_port_matches = rmx_match_usb_port(rmx_tree_buffer);
#ifdef RMX_UFS_OBSERVE
		rmx_ufs_fdt_ok = rmx_ufs_match_handoff(rmx_tree_buffer);
#endif
#endif
		pr_info("RMX618_LAYOUT: locked 12 measured ranges, console-only ramoops\n");
	}
	return result;
}
