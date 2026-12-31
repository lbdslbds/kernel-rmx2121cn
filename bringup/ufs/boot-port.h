/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_BOOT_PORT_H
#define RMX_BOOT_PORT_H
/* Only one reset signature was observed. No host, active link or unreadable
 * register gets treated as an idle peripheral. No MAC reads in this state.
 */
static inline bool rmx_port_parked(const u32 *words, unsigned int n)
{
	static const u32 parked[] = {
		0, 0x20180724, 0x10010000, 0x101, 0x10411021, 1, 0, 0, 0, 0, 0x4f,
		0x00a44400, 0x40801000, 0x00900442, 0x02000000, 0, 0x60000007,
	};
	unsigned int i;

	if (!words || n != sizeof(parked) / sizeof(parked[0]))
		return false;
	for (i = 0; i < n; i++)
		if (words[i] != parked[i])
			return false;
	return true;
}

#define RMX_PORT_TRIES 126U
/* RGS_CHRDET, MT6359P CHR_CON0[0]. Two consecutive samples, taken 40 ms
 * apart, must agree. A failed PMIF transaction aborts the entire attempt.
 */
static inline int rmx_port_cable(u32 raw, u32 *consecutive)
{
	if (raw >= 0xffff || *consecutive > 1)
		return -1;
	*consecutive = (raw & 1) ? *consecutive + 1 : 0;
	return *consecutive == 2;
}

static inline bool rmx_port_awake(u32 rst, u32 dev, u32 dev_rst, u32 u2,
				  u32 sts1, u32 sts2)
{
	return !((rst | dev | dev_rst) & 1) && !(u2 & 7) && !(sts1 & 0x40000000) &&
		(sts1 & 0x501) == 0x501 && sts2 != ~0U && (sts2 & 1);
}

static inline bool rmx_port_endpoints(u32 epinfo, u32 power)
{
	return epinfo == 0x808 && !(power & 0x40);
}
#endif
