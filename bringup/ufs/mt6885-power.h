/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_MT6885_POWER_H
#define RMX_MT6885_POWER_H
/* The physical bindings, this sequencing code and the adversarial fake
 * banks all agree on the limited register set. No userspace addresses,
 * target voltage, rate, gate mask or reset arguments.
 */
enum rmx_bank { RMX_INFRA, RMX_TOP, RMX_APMIXED };

struct rmx_power_io {
	u32 (*read)(enum rmx_bank bank, u32 offset);
	void (*write)(enum rmx_bank bank, u32 offset, u32 value);
	bool (*pmic)(u32 addr, u32 *value);
	bool (*enable)(u32 addr, u32 previous);
	void (*delay)(u32 us);
};

struct rmx_supply {
	u32 da, enabled, lp, selectors, trap, ext;
};

struct rmx_source {
	u32 main_con, main_pcw, main_pwr, khz, users, target, initial, selected;
	u32 pg, oc, op[4], cfg[4], votes, checked;
	u32 raw[3], measured[3], meter, restored;
};

struct rmx_cold {
	const struct rmx_power_io *hw;
	u32 boot_gates, boot_mux, boot_rails, boot_hci, boot_supply;
	u32 phase, line, pm_bad, pm_write, samples, pll, pcw, pll_start;
	u32 first_gates, first_mux, rst_before, asserted, held, released;
	u32 gates_off, mux_slow, mux_off, gates_on, mux_on, clock_writes;
	u32 restored, rollback, ref_on, complete, checkpoints;
	struct rmx_supply pre, active;
	struct rmx_phy_result phy;
	struct rmx_source src;
};

/* MT6885 differs from MT8192. CLK_CFG_12[18:16] and UPDATE1[19].
 * Never gate AES (bit 29), USB, PMIF, the CPU bus or a shared PLL.
 */
#define C_CG2		0x50003800U
#define C_CG3		0x20U
#define C_BRANCH	(C_CG2 | C_CG3)
#define C_AES		0x20000000U
#define C_SYS		0x50000800U
#define C_RHCI		0x8000U
#define C_RLINK		0x280U
#define C_RESET		(C_RHCI | C_RLINK)
#define C_MUX		(7U << 16)
#define C_PDN		(1U << 23)
#define C_MAIN_DIV12	4U
#define C_MSDC_DIV2	6U
#define C_UPD		(1U << 19)
/* MT6359P on this board uses the second VEMC ELR at 0x1b4e.
 * Codes from LSB: VEMC=8, VUFS=12, VA12=6, VA09=2. In particular
 * the MT6359 non-P VEMC table does not describe this board.
 * CON1 contains the 22-bit MSDCPLL PCW and the post-divider.
 */
#define C_BOARD_SEL	0x26c8U
#define C_PLL_CON1	0x031d89d8U

static inline bool rmx_cold_error(struct rmx_cold *c, u32 line)
{
	if (!c->line)
		c->line = line;
	return false;
}
#define C_NEED(expr) do { if (!(expr)) return rmx_cold_error(c, __LINE__); } while (0)

static inline bool rmx_cold_pmic(struct rmx_cold *c, u32 reg, u32 *v)
{
	if (c->hw->pmic(reg, v) && *v < 0xffff)
		return true;
	c->pm_bad = reg;
	return false;
}

static const u32 rmx_ldo_ctl[4] = { 0x1cbe, 0x1d9a, 0x1c64, 0x1c40 };

static inline bool rmx_cold_supplies(struct rmx_cold *c, struct rmx_supply *v)
{
	u32 sel[4] = { 0x1b4c, 0x2024, 0x1fc0, 0x204e };
	struct rmx_supply r = { 0 };
	u32 i, x;

	C_NEED(rmx_cold_pmic(c, 0x40e, &x) && x == 0x5aa5 &&
	       rmx_cold_pmic(c, 8, &x) && x == 0x5930 &&
	       rmx_cold_pmic(c, 0xa20, &x));
	r.ext = (x >> 8) & 1;
	C_NEED(rmx_cold_pmic(c, 0x50, &x));
	r.trap = x;
	sel[0] += 2 * (r.trap & 1);
	for (i = 0; i < 4; i++) {
		C_NEED(rmx_cold_pmic(c, rmx_ldo_ctl[i], &x));
		r.enabled |= (x & 1) << i;
		r.lp |= ((x >> 1) & 1) << i;
		C_NEED(rmx_cold_pmic(c, rmx_ldo_ctl[i] + 4, &x));
		r.da |= (x & 1) << i;
		C_NEED(rmx_cold_pmic(c, sel[i], &x));
		r.selectors |= ((x >> (i ? 8 : 0)) & 15) << (i * 4);
	}
	*v = r;
	c->samples++;
	return true;
}

static inline bool rmx_same_supplies(const struct rmx_supply *a, const struct rmx_supply *b)
{
	return a->da == b->da && a->enabled == b->enabled && a->lp == b->lp &&
	       a->selectors == b->selectors && a->trap == b->trap && a->ext == b->ext;
}

/* An already live rail may be controlled by the PMIC sequencer. Leave
 * those controls intact. Only enable a missing LDO with its existing
 * board voltage selection. Never lower, retune, or turn off a supply.
 * VA09 is shared with the cabled USB diagnostic. VCCQ2 is external.
 */
static inline bool rmx_cold_rails(struct rmx_cold *c)
{
	const struct rmx_supply *p = &c->pre;
	struct rmx_supply t;
	u32 i, n, x, missing, en;

	C_NEED(rmx_cold_supplies(c, &c->pre));
	c->hw->delay(200);
	C_NEED(rmx_cold_supplies(c, &t) && rmx_same_supplies(p, &t) &&
	       p->ext && (p->da & 8) && p->da == c->boot_rails);
	missing = 15U ^ p->da;
	C_NEED(!(missing & (p->enabled | p->lp)) && !p->lp &&
	       p->trap == 1 && p->selectors == C_BOARD_SEL);
	/* Existing, quiescent hardware must have been unobservable if
	 * any rail is absent. First bring up the PHY supply, VCC last.
	 */
	C_NEED(!missing || (c->boot_hci == 1 && (c->boot_gates & C_SYS) == C_SYS));
	for (i = 3; i-- > 0;) {
		if (!(missing & (1U << i)))
			continue;
		en = rmx_ldo_ctl[i];
		C_NEED(rmx_cold_pmic(c, en, &x) && !(x & 3) &&
		       c->hw->enable(en, x));
		c->pm_write |= 1U << i;
		c->hw->delay(1000);
		for (n = 0; n < 50; n++) {
			C_NEED(rmx_cold_pmic(c, en + 4, &x));
			if (x & 1)
				break;
			c->hw->delay(100);
		}
		C_NEED(n < 50);
	}
	if (missing)
		c->hw->delay(12000);
	t.da = 15;
	t.enabled |= missing;
	C_NEED(rmx_cold_supplies(c, &c->active) && rmx_same_supplies(&t, &c->active));
	return true;
}

static inline u32 rmx_cold_gates(struct rmx_cold *c)
{
	u32 a = c->hw->read(RMX_INFRA, 0xac), b = c->hw->read(RMX_INFRA, 0xc8);

	return a == ~0U || b == ~0U ? ~0U : (a & (C_CG2 | C_AES)) | (b & C_CG3);
}

static inline u32 rmx_cold_mux(struct rmx_cold *c)
{
	u32 v = c->hw->read(RMX_TOP, 0xd0);

	return v == ~0U ? ~0U : (v >> 16) & 0x87;
}

static inline u32 rmx_cold_rst(struct rmx_cold *c)
{
	u32 h = c->hw->read(RMX_INFRA, 0x138), l = c->hw->read(RMX_INFRA, 0x148);

	return h == ~0U || l == ~0U ? ~0U : (h & C_RHCI) | (l & C_RLINK);
}

static inline u32 rmx_cold_pll(struct rmx_cold *c)
{
	u32 con = c->hw->read(RMX_APMIXED, 0x350), pwr = c->hw->read(RMX_APMIXED, 0x35c);

	return con == ~0U || pwr == ~0U ? ~0U : (con & 1) | ((pwr & 3) << 1);
}

/* MT6885 CLK_CFG_6 SPI, CLK_CFG_7 MSDC50_0 and MSDC30_1. Count even a
 * gated selection as a possible consumer. Never retune a shared PLL.
 */
static inline u32 rmx_msdc_users(struct rmx_cold *c)
{
	u32 spi = c->hw->read(RMX_TOP, 0x70), card = c->hw->read(RMX_TOP, 0x80);
	u32 a = (card >> 8) & 7, b = (card >> 16) & 7;

	if (spi == ~0U || card == ~0U)
		return ~0U;
	return (((spi >> 24) & 3) == 3) | ((a == 1 || a == 2) << 1) | ((b == 4) << 2);
}

static inline bool rmx_main_live(struct rmx_cold *c)
{
	struct rmx_source *s = &c->src;

	return s->khz && c->hw->read(RMX_APMIXED, 0x340) == s->main_con &&
	       c->hw->read(RMX_APMIXED, 0x344) == s->main_pcw &&
	       c->hw->read(RMX_APMIXED, 0x34c) == s->main_pwr;
}

static inline bool rmx_source_live(struct rmx_cold *c)
{
	if (c->src.selected == C_MAIN_DIV12)
		return rmx_main_live(c);
	return c->src.selected == C_MSDC_DIV2 && rmx_cold_pll(c) == 3 &&
	       c->pcw == C_PLL_CON1 && c->hw->read(RMX_APMIXED, 0x354) == c->pcw;
}

/* MAINPLL is an always-on system clock. A running HCI must first be
 * stopped on its original clock. An isolated one can start on MAINPLL
 * even when MSDCPLL has never had its frequency word programmed.
 */
static inline bool rmx_source_plan(struct rmx_cold *c)
{
	struct rmx_source *s = &c->src;
	bool isolated = (c->first_gates & C_SYS) == C_SYS;
	u32 mux = c->first_mux & 7;
	u64 rate;

	s->users = rmx_msdc_users(c);
	s->main_con = c->hw->read(RMX_APMIXED, 0x340);
	s->main_pcw = c->hw->read(RMX_APMIXED, 0x344);
	s->main_pwr = c->hw->read(RMX_APMIXED, 0x34c);
	C_NEED(s->main_con != ~0U && s->main_pcw != ~0U && s->main_pwr != ~0U &&
	       s->users != ~0U);
	s->target = C_MSDC_DIV2;
	if ((s->main_con & 1) && (s->main_pwr & 3) == 1) {
		rate = (u64)(s->main_pcw & 0x3fffff) * 26000;
		s->khz = rate / ((12U << 14) << ((s->main_pcw >> 24) & 7));
		C_NEED(s->khz >= 166000 && s->khz <= 208000);
		c->hw->delay(50);
		C_NEED(rmx_main_live(c));
		s->target = C_MAIN_DIV12;
	}
	s->initial = isolated ? s->target : mux;
	s->selected = s->initial;
	if (s->initial == C_MAIN_DIV12)
		return rmx_main_live(c);
	C_NEED(s->initial == C_MSDC_DIV2 && c->pcw == C_PLL_CON1 &&
	       (c->pll == 3 || (c->pll == 4 && isolated && !s->users)));
	return true;
}

/* Sample the live MT6359P comparator outputs, not the latched startup
 * history. Preserve OP_EN / OP_CFG independently of the CON0 request.
 */
static inline bool rmx_source_rails(struct rmx_cold *c, u32 step)
{
	struct rmx_source *s = &c->src;
	u32 i, pg, oc, en, cfg;

	C_NEED(rmx_cold_pmic(c, 0x98c, &pg) && rmx_cold_pmic(c, 0x1fa0, &oc));
	pg = ((pg >> 4) & 1) | ((pg >> 5) & 2) | ((pg >> 9) & 12);
	oc = (oc >> 8) & 1;
	if (!step) {
		s->pg = pg;
		s->oc = oc;
	}
	C_NEED(s->pg == pg && s->oc == oc);
	for (i = 0; i < 4; i++) {
		C_NEED(rmx_cold_pmic(c, rmx_ldo_ctl[i] + 6, &en) &&
		       rmx_cold_pmic(c, rmx_ldo_ctl[i] + 12, &cfg));
		if (!step) {
			s->op[i] = en;
			s->cfg[i] = cfg;
			if (en & 0x7fff)
				s->votes |= 1U << i;
		}
		C_NEED(s->op[i] == en && s->cfg[i] == cfg);
	}
	s->checked |= 1U << step;
	return true;
}

/* TOPCKGEN CKGEN 51 (ufs_sel), /4, 1024 cycles of 26 MHz. Claim only an
 * idle meter. The selector, prescaler and control must all be restored
 * even on timeout. A completion without a busy edge may be stale.
 */
static inline bool rmx_source_meter(struct rmx_cold *c, u32 idx)
{
	const struct rmx_power_io *io = c->hw;
	struct rmx_source *s = &c->src;
	u32 dbg, misc, sel, div, expected, pass, n, ctl, raw = 0;

	C_NEED(idx < 3 && !(s->meter & (1U << idx)) && !io->read(RMX_TOP, 0x220));
	dbg = io->read(RMX_TOP, 0x17c);
	misc = io->read(RMX_TOP, 0x140);
	sel = (dbg & 0xffffc0fcU) | (51U << 8) | 1;
	div = (misc & 0xffffffU) | (3U << 24);
	C_NEED(dbg != ~0U && misc != ~0U && !io->read(RMX_TOP, 0x220));
	io->write(RMX_TOP, 0x17c, sel);
	io->write(RMX_TOP, 0x140, div);
	if (io->read(RMX_TOP, 0x17c) != sel || io->read(RMX_TOP, 0x140) != div)
		goto restore;
	for (pass = 0; pass < 2; pass++) {
		io->write(RMX_TOP, 0x220, 0x1000);
		io->write(RMX_TOP, 0x220, 0x1010);
		for (n = 0; n <= 30; n++) {
			ctl = io->read(RMX_TOP, 0x220);
			if (ctl == ~0U)
				goto restore;
			if (!(ctl & 16))
				break;
			io->delay(10);
		}
		if (n > 30)
			goto restore;
		if (n) {
			raw = io->read(RMX_TOP, 0x224) & 0xffff;
			break;
		}
		io->write(RMX_TOP, 0x220, 0);
	}
restore:
	io->write(RMX_TOP, 0x220, 0);
	io->write(RMX_TOP, 0x17c, dbg);
	io->write(RMX_TOP, 0x140, misc);
	s->raw[idx] = raw;
	s->measured[idx] = raw * 26000 / 1024 * 4;
	C_NEED(!io->read(RMX_TOP, 0x220) && io->read(RMX_TOP, 0x17c) == dbg &&
	       io->read(RMX_TOP, 0x140) == misc);
	s->restored |= 1U << idx;
	expected = s->selected == C_MAIN_DIV12 ? s->khz : 192000;
	C_NEED(s->measured[idx] >= expected - expected / 50 &&
	       s->measured[idx] <= expected + expected / 50);
	s->meter |= 1U << idx;
	return true;
}

static inline void rmx_clock_write(struct rmx_cold *c, enum rmx_bank bank, u32 r, u32 v)
{
	c->hw->write(bank, r, v);
	c->clock_writes++;
}

static inline bool rmx_cold_pll_on(struct rmx_cold *c)
{
	const struct rmx_power_io *io = c->hw;
	u32 con, pwr;

	C_NEED(c->pcw == C_PLL_CON1 && io->read(RMX_APMIXED, 0x354) == c->pcw);
	if (c->pll == 3)
		return true;
	/* Only accept the stable, fully powered-down state. Use the
	 * existing divider and PCW. Do not switch a live consumer.
	 */
	C_NEED(c->pll == 4 && (c->first_gates & C_SYS) == C_SYS && !rmx_msdc_users(c));
	con = io->read(RMX_APMIXED, 0x350);
	pwr = io->read(RMX_APMIXED, 0x35c);
	C_NEED(!(con & 1) && (pwr & 3) == 2);
	rmx_clock_write(c, RMX_APMIXED, 0x35c, pwr | 1);
	io->delay(2);
	C_NEED(io->read(RMX_APMIXED, 0x35c) == (pwr | 1));
	rmx_clock_write(c, RMX_APMIXED, 0x35c, (pwr & ~2U) | 1);
	io->delay(2);
	C_NEED(rmx_cold_pll(c) == 2 && io->read(RMX_APMIXED, 0x350) == con);
	rmx_clock_write(c, RMX_APMIXED, 0x350, con | 1);
	io->delay(50);
	C_NEED(rmx_cold_pll(c) == 3 && io->read(RMX_APMIXED, 0x354) == c->pcw);
	c->pll_start++;
	return true;
}

static inline void rmx_cold_parent(struct rmx_cold *c, bool fast)
{
	rmx_clock_write(c, RMX_TOP, 0xd8, C_MUX);
	if (fast)
		rmx_clock_write(c, RMX_TOP, 0xd4, c->src.selected << 16);
	rmx_clock_write(c, RMX_TOP, 8, C_UPD);
	c->hw->delay(10);
}

static inline bool rmx_cold_clocks(struct rmx_cold *c)
{
	u32 gates = rmx_cold_gates(c), mux = rmx_cold_mux(c);

	C_NEED(gates != ~0U && (mux & 7) < 7 && rmx_source_live(c));
	if ((mux & 7) != c->src.selected) {
		C_NEED((gates & C_SYS) == C_SYS);
		rmx_cold_parent(c, true);
	}
	if (mux & 0x80)
		rmx_clock_write(c, RMX_TOP, 0xd8, C_PDN);
	c->hw->delay(10);
	c->mux_on = rmx_cold_mux(c);
	C_NEED(c->mux_on == c->src.selected);
	if (gates & C_CG3)
		rmx_clock_write(c, RMX_INFRA, 0xc4, C_CG3);
	if (gates & C_CG2)
		rmx_clock_write(c, RMX_INFRA, 0xa8, gates & C_CG2);
	c->hw->delay(100);
	c->gates_on = rmx_cold_gates(c);
	C_NEED(c->gates_on == (c->boot_gates & C_AES));
	return true;
}

static inline bool rmx_cold_check(struct rmx_cold *c, u32 step)
{
	struct rmx_supply r;

	C_NEED(!c->line && step < 10 && !(c->checkpoints & (1U << step)) &&
	       rmx_cold_supplies(c, &r) && rmx_same_supplies(&c->active, &r) &&
	       rmx_source_live(c) && rmx_cold_mux(c) == c->src.selected &&
	       rmx_cold_gates(c) == (c->boot_gates & C_AES) &&
	       !rmx_cold_rst(c));
	if (c->src.target == C_MAIN_DIV12) {
		C_NEED(rmx_main_live(c) && rmx_source_rails(c, step));
		if (step == 0 || step == 2 || step == 9)
			C_NEED(rmx_source_meter(c, step == 9 ? 2 : step / 2));
		C_NEED(rmx_source_live(c) && rmx_cold_mux(c) == c->src.selected);
	}
	c->checkpoints |= 1U << step;
	return true;
}

/* Before access to the host. Only the early board/USB/PMIC identity
 * checks have taken place. A missing HCI snapshot is never a CAP value.
 */
static inline bool rmx_cold_prepare(struct rmx_cold *c)
{
	C_NEED(!c->phase && !c->line);
	c->phase = 1;
	c->first_gates = rmx_cold_gates(c);
	c->first_mux = rmx_cold_mux(c);
	c->pll = rmx_cold_pll(c);
	c->pcw = c->hw->read(RMX_APMIXED, 0x354);
	c->rst_before = rmx_cold_rst(c);
	C_NEED(!c->rst_before && c->first_gates == c->boot_gates && c->first_mux == c->boot_mux &&
	       !(c->first_gates & ~(C_BRANCH | C_AES)) && !(c->first_mux & ~0x87U) &&
	       (c->first_mux & 7) < 7 && c->pll != ~0U && c->pcw != ~0U &&
	       (c->boot_hci == 1 ? !c->boot_supply :
		((c->boot_hci == 4 || c->boot_hci == 8) && c->boot_supply == 1 + 2 * c->pll)));
	C_NEED(rmx_source_plan(c) &&
	       rmx_cold_rails(c) && rmx_cold_gates(c) == c->first_gates &&
	       rmx_cold_mux(c) == c->first_mux && rmx_cold_pll(c) == c->pll);
	c->phase = 2;
	C_NEED((c->src.selected == C_MAIN_DIV12 || rmx_cold_pll_on(c)) &&
	       rmx_cold_clocks(c) && rmx_cold_check(c, 0));
	c->phase = 3;
	return true;
}

/* HCI stopped, both lists disabled, IRQ masked, RST_n held low. From the
 * first reset assertion through release only always-on system banks are
 * touched. The sole recovery operation restores clocks and releases all
 * three resets. It never permits a failed session to issue commands.
 */
static inline void rmx_cold_release(struct rmx_cold *c)
{
	c->hw->write(RMX_INFRA, 0x144, 0x80);
	c->hw->write(RMX_INFRA, 0x134, C_RHCI);
	c->hw->write(RMX_INFRA, 0x144, 0x200);
	c->hw->delay(150);
	c->released = rmx_cold_rst(c);
}

static inline bool rmx_cold_cycle(struct rmx_cold *c)
{
	const struct rmx_power_io *io = c->hw;
	bool ok = false;

	C_NEED(c->phase == 3 && !c->line && !c->complete && rmx_cold_check(c, 1));
	c->phase = 4;
	io->write(RMX_INFRA, 0x130, C_RHCI);
	io->write(RMX_INFRA, 0x140, C_RLINK);
	io->delay(150);
	c->asserted = rmx_cold_rst(c);
	if (c->asserted != C_RESET)
		goto release;
	c->phase = 5;
	rmx_clock_write(c, RMX_INFRA, 0xa4, C_CG2);
	rmx_clock_write(c, RMX_INFRA, 0xc0, C_CG3);
	io->delay(100);
	c->gates_off = rmx_cold_gates(c);
	if (c->gates_off != (C_BRANCH | (c->boot_gates & C_AES)))
		goto recover;
	c->phase = 6;
	rmx_cold_parent(c, false);
	c->mux_slow = rmx_cold_mux(c);
	if (c->mux_slow)
		goto recover;
	rmx_clock_write(c, RMX_TOP, 0xd4, C_PDN);
	io->delay(2000);
	c->mux_off = rmx_cold_mux(c);
	c->held = rmx_cold_rst(c);
	if (c->mux_off != 0x80 || c->held != C_RESET ||
	    rmx_cold_gates(c) != c->gates_off)
		goto recover;
	c->phase = 7;
	c->src.selected = c->src.target;
	if (!rmx_cold_clocks(c) || rmx_cold_rst(c) != C_RESET)
		goto recover;
	c->restored = 1;
	ok = true;
	goto release;
recover:
	c->rollback = 1;
	/* Only switch back when all three consumers are gated. */
	if (rmx_cold_gates(c) == (C_BRANCH | (c->boot_gates & C_AES))) {
		c->src.selected = c->src.initial;
		if (rmx_source_live(c))
			rmx_cold_parent(c, true);
	}
	rmx_clock_write(c, RMX_TOP, 0xd8, C_PDN);
	rmx_clock_write(c, RMX_INFRA, 0xc4, C_CG3);
	rmx_clock_write(c, RMX_INFRA, 0xa8, C_CG2);
	io->delay(150);
release:
	rmx_cold_release(c);
	C_NEED(ok && !c->released && rmx_cold_check(c, 2));
	c->phase = 8;
	return true;
}

#undef C_NEED
#endif
