/* SPDX-License-Identifier: GPL-2.0-only */
/* Only the measured board setup code can authorize registration. All
 * __initdata is consumed before init memory is freed. No media I/O here.
 */
extern int __init rmx_ro_register(u32 cap);

static int __init rmx_ro_admit(void)
{
	const u32 *v = rmx_hci_boot.values;

	if (!rmx_ufs_fdt_ok || !rmx_mtu3_allowed ||
	    rmx_hci_boot.state != RMX_HCI_SAMPLED || rmx_hci_boot.supply != 7 ||
	    v[RMX_HCI_VER] != 0x200 || v[RMX_HCI_HCE] != 1 ||
	    (v[RMX_HCI_HCS] & 63) != 15 || v[RMX_HCI_REF] != 3 ||
	    v[RMX_HCI_TR_DB] || v[RMX_HCI_TM_DB] ||
	    v[RMX_HCI_TR_RS] != 1 || v[RMX_HCI_TM_RS] != 1)
		return -ENODEV;
	return rmx_ro_register(v[RMX_HCI_CAP]);
}
late_initcall_sync(rmx_ro_admit);
