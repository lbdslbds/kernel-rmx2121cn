/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_MT6885_PHY_H
#define RMX_MT6885_PHY_H

/* Board-specific 2-lane M-PHY. Offsets within the verified 0x11fa0000
 * window. These are not offsets of the USB PHY or DME attributes.
 * Only run with the host enabled, device absent and both lists stopped.
 */
struct rmx_phy_io {
	bool (*safe)(void);
	u32 (*read)(u32 reg);
	void (*write)(u32 reg, u32 val);
};

struct rmx_phy_result {
	u32 initial, after_reset, final, written, verified, changed;
	u32 trim, tx0, tx1, alt0, alt1, failed;
};

#define RMX_PHY_LANE	0x100U
#define RMX_PHY_TX	0x8030U
#define RMX_PHY_RX	0xa050U
#define RMX_PHY_EQ	0xb000U
#define RMX_PHY_ALL	0x3fffffU

/* Top byte of TX contains two device-local quantities. Reconstruct both
 * drive settings from the current hardware, never from the boot image.
 * Round to nearest (ties up) independently for each part of the split.
 */
static inline void rmx_phy_tx(u32 trim, u32 *normal, u32 *alt)
{
	u32 sum = (trim & 31) + ((trim >> 5) & 7) + 2;
	u32 a = (5 * sum + 3) / 6;
	u32 b = (sum + 3) / 6;
	u32 c = (3 * sum + 2) / 4;
	u32 d = (sum + 2) / 4;

	*normal = ((a & 31) | (((b - 2) & 7) << 5)) * 0x101;
	*alt = (c & 31) * 0x101 | (((d - 2) & 7) * 0x110000);
}

static const u32 rmx_phy_rx[] = {
	0x04030403, 0x02010304, 0x01020101, 0x04030403,
	0x00030304, 0x0b0a0f0c, 0x000c0d0f, 0x00022525,
};

static inline u32 rmx_phy_rx_reg(u32 lane, u32 i)
{
	return RMX_PHY_RX + lane * RMX_PHY_LANE + ((i + 1) & 7) * 4;
}

/* Return the match bitmap separately from success. A reset bank is
 * expected to have different contents. No pre-reset data is saved for use
 * in programming the PHY. Bit 9*lane..9*lane+8 is RX, bits 18..21 TX.
 */
static inline bool rmx_phy_sample(const struct rmx_phy_io *io, u32 *matches)
{
	u32 lane, i, t, a, b, v, good = 0;

	if (!io->safe())
		return false;
	for (lane = 0; lane < 2; lane++) {
		u32 off = lane * RMX_PHY_LANE;

		for (i = 0; i < 8; i++) {
			v = io->read(rmx_phy_rx_reg(lane, i));
			if (v == ~0U)
				return false;
			if (v == rmx_phy_rx[i])
				good |= 1U << (lane * 9 + i);
		}
		v = io->read(RMX_PHY_EQ + off);
		if (v == ~0U)
			return false;
		if ((v & 0xf00) == 0x300)
			good |= 1U << (lane * 9 + 8);
		t = io->read(RMX_PHY_TX + off);
		v = io->read(RMX_PHY_TX + off + 4);
		if (t == ~0U || v == ~0U)
			return false;
		rmx_phy_tx(t >> 24, &a, &b);
		if ((t & 0xffff) == a)
			good |= 1U << (18 + 2 * lane);
		if (v == b)
			good |= 1U << (19 + 2 * lane);
	}
	*matches = good;
	return io->safe();
}

static inline bool rmx_phy_put(const struct rmx_phy_io *io, struct rmx_phy_result *p,
			       u32 reg, u32 mask, u32 value, u32 old)
{
	u32 n = p->written, wanted = (old & ~mask) | (value & mask);

	if (old == ~0U || n >= 22 || !io->safe() || io->read(reg) != old) {
		p->failed = reg;
		return false;
	}
	io->write(reg, wanted);
	p->written++;
	if (!io->safe() || io->read(reg) != wanted) {
		p->failed = reg;
		return false;
	}
	p->verified |= 1U << n;
	if (old != wanted)
		p->changed |= 1U << n;
	return true;
}

static inline bool rmx_phy_program(const struct rmx_phy_io *io, struct rmx_phy_result *p)
{
	u32 lane, i, reg, tx[2], a, b;

	if (p->written || p->verified || p->failed || !io->safe() ||
	    !rmx_phy_sample(io, &p->after_reset))
		return false;
	for (lane = 0; lane < 2; lane++) {
		tx[lane] = io->read(RMX_PHY_TX + lane * RMX_PHY_LANE);
		if (tx[lane] == ~0U || !(tx[lane] >> 24) || (tx[lane] >> 24) == 255) {
			p->failed = RMX_PHY_TX + lane * RMX_PHY_LANE;
			return false;
		}
		p->trim |= (tx[lane] >> 24) << (lane * 8);
	}
	for (lane = 0; lane < 2; lane++) {
		for (i = 0; i < 8; i++) {
			reg = rmx_phy_rx_reg(lane, i);
			if (!rmx_phy_put(io, p, reg, ~0U, rmx_phy_rx[i], io->read(reg)))
				return false;
		}
		reg = RMX_PHY_EQ + lane * RMX_PHY_LANE;
		if (!rmx_phy_put(io, p, reg, 0xf00, 0x300, io->read(reg)))
			return false;
	}
	for (lane = 0; lane < 2; lane++) {
		reg = RMX_PHY_TX + lane * RMX_PHY_LANE;
		rmx_phy_tx(tx[lane] >> 24, &a, &b);
		if (!rmx_phy_put(io, p, reg, 0xffff, a, tx[lane]) ||
		    !rmx_phy_put(io, p, reg + 4, ~0U, b, io->read(reg + 4)))
			return false;
		if (!lane) {
			p->tx0 = a;
			p->alt0 = b;
		} else {
			p->tx1 = a;
			p->alt1 = b;
		}
	}
	return p->verified == RMX_PHY_ALL && rmx_phy_sample(io, &p->final) &&
	       p->final == RMX_PHY_ALL;
}
#endif
