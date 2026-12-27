/* SPDX-License-Identifier: GPL-2.0-only */
/* Two matching observations of selected bits. Never infer PHY or link state. */
enum rmx_ufs_state {
	RMX_UFS_NOT_RUN, RMX_UFS_TREE_MISMATCH, RMX_UFS_PREREQ_MISSING,
	RMX_UFS_CLOCK_ERROR, RMX_UFS_MONITOR_ERROR, RMX_UFS_UNSTABLE,
	RMX_UFS_SAMPLED,
};

struct rmx_ufs_sample {
	u32 state, gated, mux, rails;
};

struct rmx_ufs_io {
	void *ctx;
	bool (*clocks)(void *ctx, u32 *cg2, u32 *cg3, u32 *cfg12);
	bool (*monitor)(void *ctx, unsigned int index, u16 *value);
};

static struct rmx_ufs_sample __init
rmx_ufs_collect(bool tree_ok, bool usb_ok, u16 chip, const struct rmx_ufs_io *io)
{
	struct rmx_ufs_sample result = { };
	u32 old_gated = 0, old_mux = 0, old_rails = 0;
	unsigned int pass, i;

	if (!tree_ok) {
		result.state = RMX_UFS_TREE_MISMATCH;
		return result;
	}
	if (!usb_ok || chip != 0x5930) {
		result.state = RMX_UFS_PREREQ_MISSING;
		return result;
	}
	for (pass = 0; pass < 2; pass++) {
		u32 cg2, cg3, cfg12, gated, mux, rails = 0;
		u16 value;

		if (!io->clocks(io->ctx, &cg2, &cg3, &cfg12) ||
		    cg2 == ~0U || cg3 == ~0U || cfg12 == ~0U || ((cfg12 >> 16) & 7) == 7) {
			result.state = RMX_UFS_CLOCK_ERROR;
			return result;
		}
		/* Preserve gate polarity. One means gated for the infra status bits. */
		gated = (cg2 & 0x70003800U) | (cg3 & (1U << 5));
		mux = (cfg12 >> 16) & 0x87;
		for (i = 0; i < 4; i++) {
			if (!io->monitor(io->ctx, i, &value) || value == 0xffff) {
				result.state = RMX_UFS_MONITOR_ERROR;
				return result;
			}
			rails |= (value & 1U) << i;
		}
		if (pass && (gated != old_gated || mux != old_mux || rails != old_rails)) {
			result.state = RMX_UFS_UNSTABLE;
			return result;
		}
		old_gated = gated;
		old_mux = mux;
		old_rails = rails;
	}
	result.state = RMX_UFS_SAMPLED;
	result.gated = old_gated;
	result.mux = old_mux;
	result.rails = old_rails;
	return result;
}
