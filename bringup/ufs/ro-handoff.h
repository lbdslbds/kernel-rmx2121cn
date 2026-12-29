/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_RO_HANDOFF_H
#define RMX_RO_HANDOFF_H
/* Re-use a live, idle UFSHCI 2.0 link. Never reset, alter power or issue
 * task management / UIC commands. No firmware descriptor is dereferenced.
 * This header also runs against synthetic MMIO in the host tests.
 */
enum rmx_reg {
	RMX_CAP = 0, RMX_VER = 8, RMX_AH = 0x18, RMX_IS = 0x20, RMX_IE = 0x24,
	RMX_CS = 0x30, RMX_CE = 0x34, RMX_AG = 0x4c, RMX_TRL = 0x50, RMX_TRH = 0x54,
	RMX_TDB = 0x58, RMX_TRS = 0x60, RMX_TML = 0x70, RMX_TMH = 0x74,
	RMX_MDB = 0x78, RMX_MRS = 0x80, RMX_REF = 0x144
};

struct rmx_handoff {
	u32 (*rd)(u32 reg);
	void (*wr)(u32 reg, u32 value);
	bool (*power)(void);
	void (*settle)(void);
	u32 cap, hcs, ag, ie, pending, tr, tm, stores;
};

static inline bool rmx_quiet(struct rmx_handoff *o, u32 tr, u32 tm, u32 ie, u32 pending)
{
	return o->power() && o->rd(RMX_CAP) == o->cap && o->rd(RMX_VER) == 0x200 &&
	       o->rd(RMX_CE) == 1 && o->rd(RMX_CS) == o->hcs && o->rd(RMX_REF) == 3 &&
	       o->rd(RMX_AG) == o->ag && !o->rd(RMX_AH) &&
	       o->rd(RMX_TRS) == tr && o->rd(RMX_MRS) == tm &&
	       o->rd(RMX_IE) == ie && o->rd(RMX_IS) == pending &&
	       !o->rd(RMX_MDB) && !o->rd(RMX_TDB);
}

static inline bool rmx_survey(struct rmx_handoff *o)
{
	/* On this pre-MCQ controller CAP[29] does not remove the legacy DB. */
	if (!o->power() || (o->cap & 0x4107001fU) != 0x0107001fU)
		return false;
	o->ie = o->rd(RMX_IE);
	o->pending = o->rd(RMX_IS);
	o->ag = o->rd(RMX_AG);
	o->hcs = o->rd(RMX_CS);
	if ((o->ie & ~0x31fffU) || (o->pending & ~0x711U) ||
	    (o->ag & 0x80100000U) || (o->hcs != 15 && o->hcs != 0x10f) ||
	    !rmx_quiet(o, 1, 1, o->ie, o->pending))
		return false;
	o->settle();
	return rmx_quiet(o, 1, 1, o->ie, o->pending);
}

static inline bool rmx_owned(struct rmx_handoff *o)
{
	return o->tr && o->tm && o->tr != o->tm && !((o->tr | o->tm) & 1023) &&
	       !o->rd(RMX_TRH) && !o->rd(RMX_TMH) &&
	       o->rd(RMX_TRL) == o->tr && o->rd(RMX_TML) == o->tm;
}

static inline void rmx_put_reg(struct rmx_handoff *o, u32 reg, u32 val)
{
	o->wr(reg, val);
	o->stores++;
}

static inline bool rmx_halt(struct rmx_handoff *o)
{
	if (!rmx_quiet(o, 1, 1, 0, 0))
		return false;
	rmx_put_reg(o, RMX_TRS, 0);
	if (!rmx_quiet(o, 0, 1, 0, 0))
		return false;
	rmx_put_reg(o, RMX_MRS, 0);
	o->settle();
	return rmx_quiet(o, 0, 0, 0, 0);
}

/* Shared list installation point for both the live handoff and the
 * separately verified fresh link. Never reuse the firmware's bases.
 */
static inline bool rmx_install_queues(struct rmx_handoff *o)
{
	const u32 reg[] = { RMX_TRL, RMX_TRH, RMX_TML, RMX_TMH };
	const u32 val[] = { o->tr, 0, o->tm, 0 };
	u32 i;

	if (!rmx_bus_span(o->tr, 1024) || !rmx_bus_span(o->tm, 1024) ||
	    o->tr == o->tm || ((o->tr | o->tm) & 1023) ||
	    !rmx_quiet(o, 0, 0, 0, 0))
		return false;
	for (i = 0; i < 4; i++) {
		if (!rmx_quiet(o, 0, 0, 0, 0))
			return false;
		rmx_put_reg(o, reg[i], val[i]);
		if (o->rd(reg[i]) != val[i])
			return false;
	}
	if (!rmx_owned(o) || !rmx_quiet(o, 0, 0, 0, 0))
		return false;
	rmx_put_reg(o, RMX_MRS, 1);
	if (!rmx_owned(o) || !rmx_quiet(o, 0, 1, 0, 0))
		return false;
	rmx_put_reg(o, RMX_TRS, 1);
	o->settle();
	return rmx_owned(o) && rmx_quiet(o, 1, 1, 0, 0);
}

static inline bool rmx_start_queues(struct rmx_handoff *o)
{
	if (!rmx_bus_span(o->tr, 1024) || !rmx_bus_span(o->tm, 1024) ||
	    o->tr == o->tm || ((o->tr | o->tm) & 1023) ||
	    !rmx_quiet(o, 1, 1, o->ie, o->pending))
		return false;
	if (o->ie)
		rmx_put_reg(o, RMX_IE, 0);
	if (!rmx_quiet(o, 1, 1, 0, o->pending))
		return false;
	if (o->pending)
		rmx_put_reg(o, RMX_IS, o->pending);
	return rmx_halt(o) && rmx_install_queues(o);
}
#endif
