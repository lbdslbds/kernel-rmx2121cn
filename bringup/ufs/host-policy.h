/* SPDX-License-Identifier: GPL-2.0-only */
/* Fixed MT6885 observation sequence, also compiled with mock I/O in CI.
 * There is no command, reset, interrupt, DMA or media submission interface.
 */
enum rmx_hci_state {
	RMX_HCI_NOT_RUN, RMX_HCI_PREREQ, RMX_HCI_POWER_ERROR,
	RMX_HCI_POWER_CHANGED, RMX_HCI_POWER_OFF, RMX_HCI_MAP_FAILED,
	RMX_HCI_INVALID, RMX_HCI_CHANGED, RMX_HCI_SAMPLED,
	RMX_HCI_POST_POWER_ERROR, RMX_HCI_POST_POWER_CHANGED,
};

enum rmx_hci_index {
	RMX_HCI_CAP, RMX_HCI_VER, RMX_HCI_HCS, RMX_HCI_HCE, RMX_HCI_REF,
	RMX_HCI_TR_DB, RMX_HCI_TM_DB, RMX_HCI_TR_RS, RMX_HCI_TM_RS, RMX_HCI_N,
};

struct rmx_hci_sample {
	u32 state, supply, values[RMX_HCI_N];
};

struct rmx_hci_io {
	void *ctx;
	bool (*supply)(void *ctx, u32 *flags);
	bool (*map)(void *ctx);
	u32 (*read)(void *ctx, u32 offset);
	void (*unmap)(void *ctx);
};

/* Only ordinary, non-destructive status/capability registers on page zero.
 * In particular, skip IS, UECPA..UECDME, UIC, DMA addresses and test muxes.
 * Doorbells are read for outstanding activity, never written or cleared.
 */
static struct rmx_hci_sample __init
rmx_hci_collect(const struct rmx_ufs_sample *boot, const struct rmx_hci_io *io)
{
	const u32 offsets[RMX_HCI_N] = {
		0x00, 0x08, 0x30, 0x34, 0x144, 0x58, 0x78, 0x60, 0x80,
	};
	struct rmx_hci_sample out = { .state = RMX_HCI_PREREQ };
	u32 supply, values[RMX_HCI_N] = { };
	unsigned int pass, i;

	/* This observer understands only the MSDCPLL/2 path of CLK_CFG_12. */
	if (boot->state != RMX_UFS_SAMPLED || boot->gated || boot->mux != 6 ||
	    boot->rails != 0xf)
		return out;
	for (pass = 0; pass < 2; pass++) {
		if (!io->supply(io->ctx, &supply) || supply & ~0xfU) {
			out.state = RMX_HCI_POWER_ERROR;
			out.supply = 0;
			return out;
		}
		if (pass && supply != out.supply) {
			out.state = RMX_HCI_POWER_CHANGED;
			out.supply = 0;
			return out;
		}
		out.supply = supply;
	}
	/* EXT_PMIC_EN1, PLL enabled, power on, isolation clear. */
	if (out.supply != 7) {
		out.state = RMX_HCI_POWER_OFF;
		return out;
	}
	if (!io->map(io->ctx)) {
		out.state = RMX_HCI_MAP_FAILED;
		return out;
	}
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < RMX_HCI_N; i++) {
			u32 val = io->read(io->ctx, offsets[i]);

			if (val == ~0U || (!val && (i == RMX_HCI_CAP || i == RMX_HCI_VER))) {
				out.state = RMX_HCI_INVALID;
				goto done;
			}
			if (pass && val != values[i]) {
				out.state = RMX_HCI_CHANGED;
				goto done;
			}
			values[i] = val;
		}
	}
	if (!io->supply(io->ctx, &supply) || (supply & ~0xfU)) {
		out.state = RMX_HCI_POST_POWER_ERROR;
		out.supply = 0;
		goto done;
	}
	if (supply != out.supply) {
		out.state = RMX_HCI_POST_POWER_CHANGED;
		out.supply = 0;
		goto done;
	}
	for (i = 0; i < RMX_HCI_N; i++)
		out.values[i] = values[i];
	out.state = RMX_HCI_SAMPLED;
done:
	io->unmap(io->ctx);
	return out;
}
