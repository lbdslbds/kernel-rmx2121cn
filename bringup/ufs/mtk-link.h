/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_MTK_LINK_H
#define RMX_MTK_LINK_H

/* MT6885 bring-up, shared verbatim with the synthetic controller. Only fixed
 * register sequences. No DME, reset, PMIC or clock arguments from userspace.
 * The early clock, rail, PLL, DMA and board checks must already have passed.
 */
struct rmx_mtk_ops {
	void (*delay)(u32 us);
	int (*reset_pin)(bool high);
	void (*hci_pulse)(void);
	int (*notify)(bool on);
	void (*hce_start)(void);
	void (*dispatch)(u32 op, u32 attr, u32 value);
	bool (*cold_cycle)(void);
	bool (*tune)(void);
};

struct rmx_link {
	struct rmx_handoff *io;
	const struct rmx_mtk_ops *ops;
	u32 phase, line, before_ce, before_cs, before_ref, running, disabled, pin, pulse;
	u32 after_ce, down, up, start, live, irq, status, uic, uic_ok, op, attr, result;
	u32 last, state, lpm, cg, pwm, connected, max_rx, max_tx, gear, rate, lanes, mode;
	u32 ent, ext, clk_off, clk_on, cycles, gated, restored, pm_events, pm_up, line_reset;
	u32 h8_cs, awake_cs;
	int low_rc, high_rc, off_rc, on_rc;
	bool ready;
};

enum rmx_mtk_regs {
	MTK_SEL = 0x22c0, MTK_PROBE = 0x22c8,
	MTK_UIC_A2 = 0x98, MTK_UIC_A3 = 0x9c, MTK_PA_ERROR = 0x38,
};

/* UniPro MIBs and MT6885 vendor MIBs. No peer SET operations. */
enum rmx_mtk_attrs {
	MTK_CTRL = 0xd0a8, MTK_SAVE = 0xd0a6, MTK_DEBUG = 0xd0a1,
	MTK_SCRAMBLE = 0x1585, MTK_LCC = 0x155e, MTK_PA_PWR = 0x1571,
	MTK_TXGEAR = 0x1568, MTK_RXGEAR = 0x1583, MTK_SERIES = 0x156a,
	MTK_TXLANES = 0x1560, MTK_RXLANES = 0x1580, MTK_MAXRX = 0x1587,
	MTK_TXCONN = 0x1561, MTK_RXCONN = 0x1581, MTK_RXTERM = 0x1584,
	MTK_TXTERM = 0x1569
};

static inline bool rmx_mtk_reject(struct rmx_link *s, u32 line)
{
	if (!s->line)
		s->line = line;
	return false;
}
#define MTK_REQUIRE(x) do { if (!(x)) return rmx_mtk_reject(s, __LINE__); } while (0)

static inline bool rmx_mtk_base(struct rmx_handoff *o)
{
	return o->power() && o->rd(RMX_CAP) == o->cap && o->rd(RMX_VER) == 0x200 &&
	       !o->rd(RMX_TDB) && !o->rd(RMX_MDB) && !o->rd(RMX_AH) &&
	       !(o->rd(RMX_AG) & 0x80100000U);
}

static inline bool rmx_mtk_snapshot(struct rmx_link *s, u32 ie, u32 pending)
{
	struct rmx_handoff *o = s->io;

	return rmx_mtk_base(o) && o->rd(RMX_CE) == s->before_ce &&
	       o->rd(RMX_CS) == s->before_cs && o->rd(RMX_REF) == s->before_ref &&
	       o->rd(RMX_TRS) == s->running && o->rd(RMX_MRS) == s->running &&
	       o->rd(RMX_AG) == o->ag && o->rd(RMX_IE) == ie && o->rd(RMX_IS) == pending;
}

static inline bool rmx_mtk_inspect(struct rmx_link *s)
{
	struct rmx_handoff *o = s->io;

	MTK_REQUIRE(!s->phase && !s->line && (o->cap & 0x4107001fU) == 0x0107001fU &&
		    rmx_mtk_base(o));
	s->phase = 1;
	s->before_ce = o->rd(RMX_CE);
	s->before_cs = o->hcs = o->rd(RMX_CS);
	s->before_ref = o->rd(RMX_REF);
	s->running = o->rd(RMX_TRS);
	o->ag = o->rd(RMX_AG);
	o->ie = o->rd(RMX_IE);
	o->pending = o->rd(RMX_IS);
	MTK_REQUIRE(s->before_ce <= 1 && !(s->before_cs & ~0x10fU) &&
		    (!s->before_ref || s->before_ref == 3) && s->running <= 1 &&
		    !(o->ie & ~0x31fffU) && !(o->pending & ~0x711U) &&
		    (!s->running || (s->before_ce && (s->before_cs & 15) == 15 &&
				     s->before_ref == 3)) &&
		    (s->before_ce || !(s->before_cs & 1)) &&
		    rmx_mtk_snapshot(s, o->ie, o->pending));
	o->settle();
	MTK_REQUIRE(rmx_mtk_snapshot(s, o->ie, o->pending));
	s->phase = 2;
	return true;
}

static inline bool rmx_mtk_wait(struct rmx_link *s, u32 reg, u32 mask, u32 expected, u32 attempts)
{
	struct rmx_handoff *o = s->io;

	while (attempts--) {
		if (!o->power())
			return false;
		s->last = o->rd(reg);
		if (s->last == ~0U)
			return false;
		if ((s->last & mask) == expected)
			return true;
		s->ops->delay(50);
	}
	return false;
}

/* The hardware reports the requested level in bit 0 and ACK in bit 1.
 * Test the actual target, not just equality of two possibly stale bits.
 */
static inline bool rmx_mtk_ref_on(struct rmx_link *s)
{
	struct rmx_handoff *o = s->io;

	if (!o->power())
		return false;
	s->on_rc = s->ops->notify(true);
	if (s->on_rc)
		return false;
	o->wr(RMX_REF, 1);
	if (!rmx_mtk_wait(s, RMX_REF, ~0U, 3, 100))
		return false;
	s->ops->delay(200);
	return o->rd(RMX_REF) == 3;
}

static inline bool rmx_mtk_reset(struct rmx_link *s)
{
	struct rmx_handoff *o = s->io;
	bool cycle_ok = true;

#ifdef CONFIG_RMX_UFS_COLD
	MTK_REQUIRE(s->ops->cold_cycle && s->ops->tune);
#endif
	MTK_REQUIRE(!!s->ops->cold_cycle == !!s->ops->tune);
	MTK_REQUIRE(s->phase == 2 && !s->line && rmx_bus_span(o->tr, 1024) &&
		    rmx_bus_span(o->tm, 1024) && o->tr != o->tm && !((o->tr | o->tm) & 1023) &&
		    rmx_mtk_snapshot(s, o->ie, o->pending));
	s->phase = 3;
	if (o->ie)
		rmx_put_reg(o, RMX_IE, 0);
	MTK_REQUIRE(rmx_mtk_snapshot(s, 0, o->pending));
	if (o->pending)
		rmx_put_reg(o, RMX_IS, o->pending);
	MTK_REQUIRE(rmx_mtk_snapshot(s, 0, 0));
	if (s->running)
		MTK_REQUIRE(rmx_halt(o));
	MTK_REQUIRE(rmx_mtk_base(o) && !o->rd(RMX_TRS) && !o->rd(RMX_MRS) &&
		    !o->rd(RMX_IS) && !o->rd(RMX_IE) && o->rd(RMX_CE) == s->before_ce);
	s->phase = 4;
	if (s->before_ce)
		o->wr(RMX_CE, 0);
	MTK_REQUIRE(rmx_mtk_wait(s, RMX_CE, ~0U, 0, 200));
	o->settle();
	MTK_REQUIRE(rmx_mtk_base(o) && !o->rd(RMX_CE) &&
		    !o->rd(RMX_TRS) && !o->rd(RMX_MRS) && !o->rd(RMX_IE));
	s->disabled = 1;
	s->phase = 5;
	/* The full reset path holds the device in reset while the local
	 * clocks are gated. Always release RST_n, even on power errors.
	 */
	s->low_rc = s->ops->reset_pin(false);
	s->ops->delay(12);
	if (!s->low_rc && s->ops->cold_cycle)
		cycle_ok = s->ops->cold_cycle();
	s->high_rc = s->ops->reset_pin(true);
	s->ops->delay(12000);
	MTK_REQUIRE(!s->low_rc && !s->high_rc && cycle_ok);
	s->pin = 1;
	s->phase = 6;
	MTK_REQUIRE(rmx_mtk_base(o) && !o->rd(RMX_CE) && !o->rd(RMX_TRS) &&
		    !o->rd(RMX_MRS) && !o->rd(RMX_IE));
	if (!s->ops->cold_cycle)
		s->ops->hci_pulse();
	s->pulse = 1;
	MTK_REQUIRE(rmx_mtk_base(o) && !o->rd(RMX_CE) && !o->rd(RMX_TRS) &&
		    !o->rd(RMX_MRS) && !o->rd(RMX_IE) && !o->rd(RMX_IS));
	s->phase = 7;
	s->last = o->rd(RMX_REF);
	MTK_REQUIRE(s->last == 3 || !s->last);
	if (!s->last || s->ops->cold_cycle)
		MTK_REQUIRE(rmx_mtk_ref_on(s));
	s->last = o->rd(RMX_REF);
	MTK_REQUIRE(s->last == 3);
	s->ops->hce_start();
	s->ops->delay(650);
	MTK_REQUIRE(rmx_mtk_wait(s, RMX_CE, ~0U, 1, 1000));
	s->after_ce = o->rd(RMX_CE);
	MTK_REQUIRE(rmx_mtk_wait(s, RMX_CS, 8, 8, 1000));
	s->down = o->rd(RMX_CS);
	/* HCS.DevicePresent MUST have dropped, even with a live boot link. */
	MTK_REQUIRE(s->after_ce == 1 && !(s->down & ~0x10eU) &&
		    (s->down & 8) && rmx_mtk_base(o) && o->rd(RMX_REF) == 3 &&
		    !o->rd(RMX_IE) && !o->rd(RMX_IS) && !o->rd(RMX_MRS) && !o->rd(RMX_TRS));
	o->ag = o->rd(RMX_AG);
	if (s->ops->tune)
		MTK_REQUIRE(s->ops->tune() && rmx_mtk_base(o) && o->rd(RMX_CS) == s->down);
	s->phase = 8;
	return true;
}

static inline bool rmx_mtk_idle(struct rmx_link *s, bool queues)
{
	struct rmx_handoff *o = s->io;

	return rmx_mtk_base(o) && o->rd(RMX_CE) == 1 && o->rd(RMX_REF) == 3 &&
	       !o->rd(RMX_IE) && !o->rd(RMX_IS) && o->rd(RMX_TRS) == (u32)queues &&
	       o->rd(RMX_MRS) == (u32)queues && (!queues || rmx_owned(o));
}

/* UIC runs with transfer IRQ masked, all doorbells clear and no SCSI
 * command in flight. Keep the UIC and power completion bits separate.
 */
static inline bool rmx_mtk_uic(struct rmx_link *s, u32 op, u32 attr, u32 arg, u32 *value)
{
	struct rmx_handoff *o = s->io;
	u32 event = op == 0x17 ? 0x40 : op == 0x18 ? 0x20 :
		    op == 2 && attr == MTK_PA_PWR ? 0x10 : 0;
	u32 valid = 0x400 | event | (op == 0x16 ? 0x104 : 0);
	u32 n, cs;

	MTK_REQUIRE(!s->line && !s->ready && rmx_mtk_idle(s, s->live));
	cs = s->last = o->rd(RMX_CS);
	if (op == 0x18) {
		/* MT6885 clears DP, UTRLRDY and UTMRLRDY in Hibern8. Only
		 * HIBER_EXIT is legal here and only after a verified ENTER
		 * and an acknowledged reference-clock cycle. No transfer
		 * admission or active-link check may accept this state.
		 */
		MTK_REQUIRE(!attr && !arg && !value && s->phase == 25 && s->live && s->start &&
			    s->cycles < 4 && s->ent == s->cycles + 1 && s->ext == s->cycles &&
			    s->clk_on == s->ent && s->clk_off == s->ent && s->state == 3 &&
			    s->gated == (1U << s->ent) - 1 && s->restored == (1U << s->ext) - 1 &&
			    s->op == 0x17 && s->h8_cs == 0x108 && s->status == s->h8_cs &&
			    cs == s->h8_cs);
	} else {
		MTK_REQUIRE(s->phase < 21 || (s->phase == 21 && op == 0x17) || s->phase == 26);
		MTK_REQUIRE(s->start ? cs == o->hcs : (cs & 0x39) == 8);
	}
	s->op = op;
	s->attr = attr;
	s->uic++;
	s->ops->dispatch(op, attr, arg);
	for (n = 0; n < 5000; n++) {
		s->irq = o->rd(RMX_IS);
		if (s->irq & ~valid)
			break;
		if ((s->irq & (0x400 | event)) == (0x400 | event))
			break;
		s->ops->delay(50);
	}
	s->status = o->rd(RMX_CS);
	s->result = o->rd(MTK_UIC_A2) & 0xff;
	MTK_REQUIRE(n < 5000 && !(s->irq & ~valid) && !s->result && !(s->status & ~0x10fU) &&
		    (s->status & 8) && (!event || (s->status & 0x700) == 0x100));
	if (op == 0x16) {
		/* Only the expected LINE RESET indication at link establishment. */
		s->line_reset = o->rd(MTK_PA_ERROR);
		MTK_REQUIRE((!s->line_reset && !(s->irq & 4)) ||
			    (s->line_reset == 0x80000010U && !o->rd(0x3c) &&
			     !o->rd(0x40) && !o->rd(0x44) && !o->rd(0x48)));
	}
	if (value)
		*value = s->last = o->rd(MTK_UIC_A3);
	o->wr(RMX_IS, s->irq);
	MTK_REQUIRE(!o->rd(RMX_IS));
	s->uic_ok++;
	return true;
}

static inline bool rmx_mtk_get(struct rmx_link *s, u32 id, u32 *val)
{
	return rmx_mtk_uic(s, 1, id, 0, val) && *val != ~0U;
}

static inline bool rmx_mtk_set(struct rmx_link *s, u32 id, u32 val)
{
	return rmx_mtk_uic(s, 2, id, val, 0);
}

static inline bool rmx_mtk_is(struct rmx_link *s, u32 id, u32 val)
{
	u32 actual;

	return rmx_mtk_get(s, id, &actual) && actual == val;
}

static inline bool rmx_mtk_state(struct rmx_link *s, u32 state)
{
	struct rmx_handoff *o = s->io;
	u32 prior = o->rd(MTK_SEL);
	bool ok;

	s->last = prior;
	if (prior && prior != 0x20)
		return false;
	if (!prior)
		o->wr(MTK_SEL, 0x20);
	ok = rmx_mtk_wait(s, MTK_PROBE, 0xf0000000U, state << 28, 400);
	s->state = s->last >> 28;
	if (!prior && o->power())
		o->wr(MTK_SEL, 0);
	return ok && o->rd(MTK_SEL) == prior;
}

static inline bool rmx_mtk_startup(struct rmx_link *s)
{
	struct rmx_handoff *o = s->io;
	u32 x;

	MTK_REQUIRE(s->phase == 8 && s->pin && s->disabled && s->pulse && !s->start);
	s->phase = 9;
	MTK_REQUIRE(rmx_mtk_get(s, MTK_CTRL, &s->lpm) && s->lpm <= 1);
	if (s->lpm)
		MTK_REQUIRE(rmx_mtk_set(s, MTK_CTRL, 0) && rmx_mtk_is(s, MTK_CTRL, 0));
	MTK_REQUIRE(rmx_mtk_get(s, MTK_SAVE, &x) && rmx_mtk_set(s, MTK_SAVE, x & ~64U));
	MTK_REQUIRE(rmx_mtk_set(s, MTK_SCRAMBLE, 0));
	s->phase = 10;
	MTK_REQUIRE(rmx_mtk_uic(s, 0x16, 0, 0, 0));
	s->up = o->rd(RMX_CS);
	MTK_REQUIRE((s->up == 15 || s->up == 0x10f) && rmx_mtk_state(s, 2));
	s->start = 1;
	o->hcs = s->up;
	s->phase = 11;
	MTK_REQUIRE(rmx_mtk_set(s, MTK_LCC, 0));
	MTK_REQUIRE(rmx_mtk_get(s, MTK_SAVE, &x) && rmx_mtk_set(s, MTK_SAVE, x | 13) &&
		    rmx_mtk_get(s, MTK_SAVE, &s->cg) && (s->cg & 77) == 13);
	MTK_REQUIRE(rmx_mtk_get(s, MTK_DEBUG, &x) && rmx_mtk_set(s, MTK_DEBUG, x & ~32U));
	MTK_REQUIRE(rmx_mtk_get(s, MTK_PA_PWR, &s->pwm) && s->pwm == 0x55 &&
		    rmx_mtk_is(s, MTK_TXGEAR, 1) && rmx_mtk_is(s, MTK_RXGEAR, 1) &&
		    rmx_mtk_is(s, MTK_TXLANES, 1) && rmx_mtk_is(s, MTK_RXLANES, 1));
	o->hcs = o->rd(RMX_CS);
	MTK_REQUIRE(o->hcs == s->up && rmx_quiet(o, 0, 0, 0, 0));
	s->phase = 12;
	return true;
}

static inline bool rmx_mtk_lists(struct rmx_link *s)
{
	MTK_REQUIRE(!s->line && s->phase == 12 && !s->live && s->start &&
		    rmx_install_queues(s->io));
	s->live = 1;
	s->phase = 13;
	return true;
}

static inline bool rmx_mtk_readback(struct rmx_link *s)
{
	u32 x;

	MTK_REQUIRE(rmx_mtk_state(s, 2) && rmx_mtk_is(s, MTK_PA_PWR, 0x11) &&
		    rmx_mtk_is(s, MTK_SERIES, 2) && rmx_mtk_is(s, MTK_RXGEAR, s->gear) &&
		    rmx_mtk_is(s, MTK_TXGEAR, s->gear) && rmx_mtk_is(s, MTK_RXLANES, 2) &&
		    rmx_mtk_is(s, MTK_TXLANES, 2) && rmx_mtk_get(s, MTK_SAVE, &x) &&
		    (x & 77) == 13 && rmx_mtk_get(s, MTK_DEBUG, &x) && !(x & 32));
	return true;
}

static inline bool rmx_mtk_fast(struct rmx_link *s)
{
	/* Device timeouts for TC0/TC1 and the host DME timers used by ACK. */
	static const u32 timing[] = { 0x1fff, 0xffff, 0x7fff };
	u32 i;

	MTK_REQUIRE(s->phase == 16 && s->live && !s->line);
	s->phase = 17;
	MTK_REQUIRE(rmx_mtk_get(s, MTK_RXCONN, &s->connected) && s->connected == 2 &&
		    rmx_mtk_is(s, MTK_TXCONN, 2));
	MTK_REQUIRE(rmx_mtk_get(s, MTK_MAXRX, &s->max_rx) &&
		    rmx_mtk_uic(s, 3, MTK_MAXRX, 0, &s->max_tx));
	MTK_REQUIRE(s->max_rx >= 1 && s->max_rx <= 4 && s->max_tx >= 1 && s->max_tx <= 4);
	s->gear = s->max_rx < s->max_tx ? s->max_rx : s->max_tx;
	if (s->gear > 3)
		s->gear = 3;
	s->phase = 18;
	MTK_REQUIRE(rmx_mtk_set(s, MTK_RXGEAR, s->gear) && rmx_mtk_set(s, MTK_RXLANES, 2) &&
		    rmx_mtk_set(s, MTK_RXTERM, 1) && rmx_mtk_set(s, MTK_TXGEAR, s->gear) &&
		    rmx_mtk_set(s, MTK_TXLANES, 2) && rmx_mtk_set(s, MTK_TXTERM, 1) &&
		    rmx_mtk_set(s, MTK_SERIES, 2));
	for (i = 0; i < 6; i++)
		MTK_REQUIRE(rmx_mtk_set(s, 0x15b0 + i, timing[i % 3]));
	for (i = 0; i < 3; i++)
		MTK_REQUIRE(rmx_mtk_set(s, 0xd041 + i, timing[i]));
	s->phase = 19;
	MTK_REQUIRE(rmx_mtk_set(s, MTK_PA_PWR, 0x11));
	s->ops->delay(1000);
	s->io->hcs = s->io->rd(RMX_CS);
	MTK_REQUIRE(s->io->hcs == 0x10f && rmx_mtk_readback(s) &&
		    rmx_quiet(s->io, 1, 1, 0, 0));
	s->mode = 0x11;
	s->lanes = 2;
	s->rate = 2;
	s->phase = 20;
	return true;
}

/* PM is serialized at explicitly drained boundaries. No timer can race
 * the next SCSI request. Never release XO without both H8 indications.
 */
static inline bool rmx_mtk_sleep(struct rmx_link *s)
{
	struct rmx_handoff *o = s->io;

	MTK_REQUIRE(!s->ready && !s->line && s->phase == 20 && s->live && s->cycles < 4 &&
		    rmx_owned(o) && rmx_quiet(o, 1, 1, 0, 0) && rmx_mtk_state(s, 2));
	s->phase = 21;
	MTK_REQUIRE(rmx_mtk_uic(s, 0x17, 0, 0, 0) && rmx_mtk_state(s, 3));
	s->h8_cs = o->rd(RMX_CS);
	MTK_REQUIRE(s->h8_cs == 0x108 && s->status == s->h8_cs);
	s->ent++;
	s->ops->delay(1000);
	MTK_REQUIRE(rmx_mtk_idle(s, true) && rmx_mtk_state(s, 3) && o->rd(RMX_CS) == s->h8_cs);
	s->phase = 22;
	o->wr(RMX_REF, 0);
	if (!rmx_mtk_wait(s, RMX_REF, ~0U, 0, 100)) {
		/* Restore the clock request; never resume I/O on a timeout. */
		(void)rmx_mtk_ref_on(s);
		return rmx_mtk_reject(s, __LINE__);
	}
	s->clk_off++;
	s->off_rc = s->ops->notify(false);
	if (s->off_rc) {
		(void)rmx_mtk_ref_on(s);
		return rmx_mtk_reject(s, __LINE__);
	}
	s->gated |= 1U << s->cycles;
	s->phase = 23;
	return true;
}

static inline bool rmx_mtk_wake(struct rmx_link *s)
{
	struct rmx_handoff *o = s->io;
	bool stable;

	MTK_REQUIRE(!s->ready && !s->line && s->phase == 23 && s->cycles < 4 && o->power());
	stable = o->rd(RMX_REF) == 0;
	s->phase = 24;
	MTK_REQUIRE(rmx_mtk_ref_on(s) && stable);
	s->clk_on++;
	MTK_REQUIRE(rmx_mtk_idle(s, true) && rmx_mtk_state(s, 3));
	s->phase = 25;
	MTK_REQUIRE(rmx_mtk_uic(s, 0x18, 0, 0, 0) && rmx_mtk_state(s, 2));
	MTK_REQUIRE(rmx_mtk_wait(s, RMX_CS, ~0U, 0x10f, 100));
	s->awake_cs = o->rd(RMX_CS);
	MTK_REQUIRE(s->awake_cs == 0x10f && s->awake_cs == o->hcs);
	s->ext++;
	s->ops->delay(1000);
	s->phase = 26;
	MTK_REQUIRE(rmx_quiet(o, 1, 1, 0, 0) && rmx_mtk_readback(s) &&
		    rmx_owned(o) && rmx_quiet(o, 1, 1, 0, 0));
	s->restored |= 1U << s->cycles;
	s->cycles++;
	s->phase = 20;
	return true;
}
#undef MTK_REQUIRE
#endif
