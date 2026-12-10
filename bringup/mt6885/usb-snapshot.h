/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/crc32.h>

/* Fixed order, shared with recover_snapshot.py. Capture each register once.
 * Vary the line lengths so aligned memory errors hit different bits across
 * copies. CRC covers the exact lower-case ASCII hex, independent of endian.
 */
struct rmx_snapshot {
	u32 mac_present, id, sub, cap, reset, dev, dev_rst, sts1, sts2, otg, u2;
	u32 acr1, acr5, acr6, dtm0, dtm1, phya1, epinfo, power, devctl;
};

static void __init rmx_log_snapshot(const struct rmx_snapshot *s)
{
	const u32 words[] = {
		s->mac_present, s->id, s->sub, s->cap, s->reset, s->dev,
		s->dev_rst, s->sts1, s->sts2, s->otg, s->u2, s->acr1,
		s->acr5, s->acr6, s->dtm0, s->dtm1, s->phya1,
		s->epinfo, s->power, s->devctl,
	};
	char data[8 * ARRAY_SIZE(words) + 1];
	u32 crc;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(words); i++)
		scnprintf(data + 8 * i, 9, "%08x", words[i]);
	crc = crc32_le(~0U, (const u8 *)data, sizeof(data) - 1) ^ ~0U;
	for (i = 0; i < 63; i++)
		pr_info("RMX618USB1:%s%08x %02u%*s.\n", data, crc, i,
			(int)((i * 13) % 31), "");
}

#if RMX_LAYOUT_QEMU
/* Synthetic data proves the codec in the same kernel without touching MMIO. */
static int __init rmx_test_snapshot(void)
{
	const struct rmx_snapshot test = {
		.mac_present = 1, .id = 0x20180724, .sub = 0x12345678,
		.cap = 0x101, .sts1 = 0x501, .sts2 = 1, .otg = 0x200,
		.acr1 = 0x7700, .acr5 = 0xabcdef01, .acr6 = 0xc0000000,
		.dtm1 = 0x2024, .phya1 = 0x20000000, .epinfo = 0x706,
		.power = 0x60, .devctl = 1,
	};

	rmx_log_snapshot(&test);
	return 0;
}
late_initcall(rmx_test_snapshot);
#endif
