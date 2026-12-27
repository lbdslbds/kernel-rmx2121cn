/* SPDX-License-Identifier: GPL-2.0-only */
/* Read-only match on the copied OEM tree. No new aliases, supplies or drivers. */
#define RMX_UFS_VEMC "/pwrap@10026000/mt6359-pmic/mt6359regulator/ldo_vemc"
static bool __init rmx_ufs_match_handoff(const void *fdt)
{
	const fdt64_t host_reg[] = {cpu_to_fdt64(0x11270000), cpu_to_fdt64(0x2300)};
	const fdt64_t phy_reg[] = {cpu_to_fdt64(0x11fa0000), cpu_to_fdt64(0xc000)};
	const fdt64_t top_reg[] = {cpu_to_fdt64(0x10000000), cpu_to_fdt64(0x1000)};
	const fdt32_t irq[] = {cpu_to_fdt32(0), cpu_to_fdt32(105), cpu_to_fdt32(4)};
	const fdt32_t two = cpu_to_fdt32(2), one = cpu_to_fdt32(1);
	const fdt32_t rates[14] = { 0 };
	const char names[] = "ufs-clk\0ufs-unipro-clk\0ufs-mp-clk\0ufs-crypto-clk\0"
		"ufs-vendor-crypto-clk-mux\0ufs-vendor-crypto-normal-parent-clk\0"
		"ufs-vendor-crypto-perf-parent-clk";
	const char * const absent[] = {
		"status", "interrupt-parent", "interrupts-extended", "phys", "iommus",
		"power-domains", "resets", "vccq-supply", "vccq2-supply",
	};
	int host = fdt_path_offset(fdt, "/ufshci@11270000");
	int phy = fdt_path_offset(fdt, "/ufs_mphy@11fa0000");
	int top = fdt_path_offset(fdt, "/topckgen@10000000");
	int infra = fdt_path_offset(fdt, "/infracfg_ao@10001000");
	int vcc = fdt_path_offset(fdt, RMX_UFS_VEMC);
	const int providers[] = {infra, top, vcc};
	const u32 ids[] = {80, 63, 65, 81, 50, 106, 76};
	fdt32_t clocks[14], handles[3];
	unsigned int i;

	if (host < 0 || phy < 0 || !rmx_match_usb_power_nodes(fdt))
		return false;
	for (i = 0; i < ARRAY_SIZE(providers); i++) {
		u32 id;

		if (providers[i] < 0 || fdt_getprop(fdt, providers[i], "status", NULL))
			return false;
		id = fdt_get_phandle(fdt, providers[i]);
		if (!id || id == ~0U || fdt_node_offset_by_phandle(fdt, id) != providers[i])
			return false;
		handles[i] = cpu_to_fdt32(id);
	}
	for (i = 0; i < ARRAY_SIZE(ids); i++) {
		clocks[i * 2] = handles[i < 4 ? 0 : 1];
		clocks[i * 2 + 1] = cpu_to_fdt32(ids[i]);
	}
	for (i = 0; i < ARRAY_SIZE(absent); i++)
		if (fdt_getprop(fdt, host, absent[i], NULL))
			return false;
#define RMX_UFS_PROP(n, k, v) rmx_property_matches(fdt, n, k, v, sizeof(v))
	return RMX_UFS_PROP(host, "compatible", "mediatek,ufshci") &&
	       RMX_UFS_PROP(host, "reg", host_reg) &&
	       RMX_UFS_PROP(host, "interrupts", irq) &&
	       RMX_UFS_PROP(host, "clock-names", names) &&
	       RMX_UFS_PROP(host, "clocks", clocks) &&
	       RMX_UFS_PROP(host, "freq-table-hz", rates) &&
	       rmx_property_matches(fdt, host, "lanes-per-direction", &two, 4) &&
	       rmx_property_matches(fdt, host, "vcc-supply", &handles[2], 4) &&
	       rmx_property_matches(fdt, host, "vcc-fixed-regulator", NULL, 0) &&
	       RMX_UFS_PROP(vcc, "regulator-name", "vemc") &&
	       RMX_UFS_PROP(top, "reg", top_reg) &&
	       RMX_UFS_PROP(top, "compatible", "mediatek,topckgen\0syscon") &&
	       rmx_property_matches(fdt, top, "#clock-cells", &one, 4) &&
	       rmx_property_matches(fdt, infra, "#clock-cells", &one, 4) &&
	       !fdt_getprop(fdt, phy, "status", NULL) &&
	       !fdt_getprop(fdt, phy, "#phy-cells", NULL) &&
	       !fdt_getprop(fdt, phy, "clocks", NULL) &&
	       RMX_UFS_PROP(phy, "compatible", "mediatek,ufs_mphy") &&
	       RMX_UFS_PROP(phy, "reg", phy_reg);
#undef RMX_UFS_PROP
}
#undef RMX_UFS_VEMC
