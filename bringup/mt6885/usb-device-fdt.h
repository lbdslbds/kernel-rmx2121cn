/* SPDX-License-Identifier: GPL-2.0-only */
/* Short, cabled, device-only diagnostic. Firmware owns the live clocks
 * and both rails. The MTU3 probe separately checks the actual handoff.
 */
#include <dt-bindings/phy/phy.h>

/* Keep only an allowlisted category. Never forward the firmware command
 * line into logs or userspace. Missing, duplicate and unknown values are 0.
 */
static u32 __init rmx_boot_category(const char *args, int len)
{
	static const char key[] = "androidboot.bootreason=";
	static const struct { const char *word; u32 code; } known[] = {
		{ "reboot", 1 }, { "watchdog", 2 }, { "Watchdog", 2 },
		{ "wdt", 2 }, { "WDT", 2 }, { "kernel_panic", 3 },
		{ "power_key", 4 }, { "powerkey", 4 }, { "usb", 5 },
		{ "hard_reset", 6 },
	};
	int i = 0, seen = 0;
	u32 result = 0;

	if (!args || len < 1 || args[len - 1] || memchr(args, 0, len - 1))
		return 0;
	while (i < len - 1) {
		int start, n;
		unsigned int j;

		while (args[i] == ' ' || args[i] == '\t')
			i++;
		start = i;
		while (args[i] && args[i] != ' ' && args[i] != '\t')
			i++;
		n = i - start;
		if (n < (int)sizeof(key) - 1 || memcmp(args + start, key, sizeof(key) - 1))
			continue;
		if (seen++)
			return 0;
		start += sizeof(key) - 1;
		for (j = 0; j < ARRAY_SIZE(known); j++)
			if (strlen(known[j].word) == (unsigned int)(i - start) &&
			    !memcmp(args + start, known[j].word, i - start))
				result = known[j].code;
	}
	return result;
}

static int __init rmx_inherited_toprgu(void *fdt)
{
	const fdt64_t reg[] = { cpu_to_fdt64(0x10007000), cpu_to_fdt64(0x1000) };
	const fdt32_t irq[] = { cpu_to_fdt32(0), cpu_to_fdt32(433), cpu_to_fdt32(4) };
	int n = fdt_path_offset(fdt, "/toprgu@10007000");
	int chosen = fdt_path_offset(fdt, "/chosen"), len = 0, ret;
	const char *args;
	u32 category;

	if (n < 0 || chosen < 0 ||
	    !rmx_property_matches(fdt, n, "compatible", "mediatek,toprgu", sizeof("mediatek,toprgu")) ||
	    !rmx_property_matches(fdt, n, "reg", reg, sizeof(reg)) ||
	    !rmx_property_matches(fdt, n, "interrupts", irq, sizeof(irq)) ||
	    fdt_getprop(fdt, n, "status", NULL) ||
	    fdt_getprop(fdt, n, "realme,boot-category", NULL))
		return -ENODEV;
	args = fdt_getprop(fdt, chosen, "bootargs", &len);
	category = rmx_boot_category(args, len);
	ret = fdt_setprop_string(fdt, n, "compatible", "realme,rmx2121-inherited-toprgu");
	if (ret)
		return ret;
	return fdt_setprop_u32(fdt, n, "realme,boot-category", category);
}

static int __init rmx_device_tree_usb(void *fdt)
{
	const u32 port_id = 0x618001, supply_id = 0x618002;
	const fdt64_t mac[] = {
		cpu_to_fdt64(0x11201000), cpu_to_fdt64(0x2e00),
		cpu_to_fdt64(0x11203e00), cpu_to_fdt64(0x100),
	};
	const fdt64_t phy[] = { cpu_to_fdt64(0x11e40000), cpu_to_fdt64(0x1000) };
	const fdt32_t irq[] = { cpu_to_fdt32(0), cpu_to_fdt32(96), cpu_to_fdt32(4) };
	const fdt32_t phys[] = { cpu_to_fdt32(port_id), cpu_to_fdt32(PHY_TYPE_USB2) };
	const fdt32_t two = cpu_to_fdt32(2), three = cpu_to_fdt32(3);
	const char * const disable[] = {
		"/mtu3_0@11200000", "/usb0phy@11e40000", "/usb_xhci@11200000",
		"/usb3@11200000", "/usbphy", "/usb3_phy", "/extcon_usb",
	};
	int i, n, port, rc, gic = fdt_path_offset(fdt, "/interrupt-controller");
	int orig = fdt_path_offset(fdt, disable[0]);
	fdt32_t parent;

	if (gic < 0 || orig < 0 || !fdt_get_phandle(fdt, gic) ||
	    !rmx_match_usb_power_nodes(fdt) || !rmx_match_usb_port(fdt))
		return -ENODEV;
	parent = cpu_to_fdt32(fdt_get_phandle(fdt, gic));
	if (!rmx_property_matches(fdt, 0, "#address-cells", &two, 4) ||
	    !rmx_property_matches(fdt, 0, "#size-cells", &two, 4) ||
	    !rmx_property_matches(fdt, 0, "interrupt-parent", &parent, 4) ||
	    !rmx_property_matches(fdt, gic, "#interrupt-cells", &three, 4) ||
	    !rmx_property_matches(fdt, gic, "compatible", "arm,gic-v3", sizeof("arm,gic-v3")) ||
	    !rmx_property_matches(fdt, orig, "interrupts", irq, sizeof(irq)) ||
	    fdt_node_offset_by_phandle(fdt, port_id) != -FDT_ERR_NOTFOUND ||
	    fdt_node_offset_by_phandle(fdt, supply_id) != -FDT_ERR_NOTFOUND)
		return -EINVAL;

#define RMX_SET(op) do { rc = (op); if (rc < 0) return rc; } while (0)
#define RMX_STR(k, v) RMX_SET(fdt_setprop_string(fdt, n, k, v))
#define RMX_U32(k, v) RMX_SET(fdt_setprop_u32(fdt, n, k, v))
#define RMX_FLAG(k) RMX_SET(fdt_setprop(fdt, n, k, NULL, 0))
	for (i = 0; i < ARRAY_SIZE(disable); i++) {
		n = fdt_path_offset(fdt, disable[i]);
		if (n < 0)
			return n;
		RMX_STR("status", "disabled");
	}
	/* No GPIO, PMIC writes or programmable voltage. This represents the
	 * existing VUSB supply for this boot only, at the OEM nominal value.
	 */
	RMX_SET(n = fdt_add_subnode(fdt, 0, "rmx-usb-supply"));
	RMX_STR("compatible", "regulator-fixed");
	RMX_STR("regulator-name", "rmx-inherited-vusb");
	RMX_U32("phandle", supply_id);
	RMX_U32("regulator-min-microvolt", 3000000);
	RMX_U32("regulator-max-microvolt", 3000000);
	RMX_FLAG("regulator-always-on");

	RMX_SET(n = fdt_add_subnode(fdt, 0, "rmx-tphy"));
	RMX_STR("compatible", "mediatek,generic-tphy-v2");
	RMX_FLAG("realme,cabled-device-session");
	RMX_U32("#address-cells", 2);
	RMX_U32("#size-cells", 2);
	RMX_FLAG("ranges");
	RMX_SET(port = fdt_add_subnode(fdt, n, "phy@11e40000"));
	n = port;
	RMX_U32("phandle", port_id);
	RMX_U32("#phy-cells", 1);
	RMX_SET(fdt_setprop(fdt, n, "reg", phy, sizeof(phy)));

	RMX_SET(n = fdt_add_subnode(fdt, 0, "usb@11201000"));
	RMX_STR("compatible", "mediatek,mtu3");
	RMX_FLAG("realme,checked-device-only");
	RMX_SET(fdt_setprop(fdt, n, "reg", mac, sizeof(mac)));
	RMX_SET(fdt_setprop(fdt, n, "reg-names", "mac\0ippc", sizeof("mac\0ippc")));
	RMX_SET(fdt_setprop(fdt, n, "interrupts", irq, sizeof(irq)));
	RMX_STR("interrupt-names", "device");
	RMX_SET(fdt_setprop(fdt, n, "phys", phys, sizeof(phys)));
	RMX_U32("vusb33-supply", supply_id);
	RMX_U32("mediatek,u3p-dis-msk", 1);
	RMX_STR("dr_mode", "peripheral");
	RMX_STR("maximum-speed", "high-speed");
	RMX_SET(rmx_inherited_toprgu(fdt));
#undef RMX_FLAG
#undef RMX_U32
#undef RMX_STR
#undef RMX_SET
	return 0;
}
