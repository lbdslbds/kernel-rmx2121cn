/* SPDX-License-Identifier: GPL-2.0-only */
/* Isolated MT6885 physical build only. No driver capable of accessing
 * PMIF SWINF2 or this M-PHY concurrently is built into this kernel.
 */
#include <linux/iopoll.h>
#include <linux/mfd/mt6359/registers.h>
#include <linux/mfd/mt6359p/registers.h>
#include "mt6885-phy.h"
#include "mt6885-power.h"

#if defined(CONFIG_MFD_MT6397) || defined(CONFIG_MTK_PMIC_WRAP) || \
	defined(CONFIG_SCSI_UFS_CRYPTO) || defined(CONFIG_ARCH_MEDIATEK)
#error Conflicting MT6885 peripheral ownership
#endif

static void __iomem *rmx_pmif, *rmx_mphy;
static u32 rmx_early_ce, rmx_early_cs, rmx_early_ref, rmx_early_lists;

static void __iomem *rmx_bank_base(enum rmx_bank bank)
{
	return bank == RMX_INFRA ? rr.infra : bank == RMX_TOP ? rr.top : rr.pll;
}

static u32 rmx_sys_read(enum rmx_bank bank, u32 reg)
{
	return readl(rmx_bank_base(bank) + reg);
}

static void rmx_sys_write(enum rmx_bank bank, u32 reg, u32 value)
{
	writel(value, rmx_bank_base(bank) + reg);
}

/* MT6885 ARB_V3, byte addresses. Never cancel a pending transaction.
 * Poll the dedicated AP port synchronously under rmx_ro_lock. The early
 * read-only collector has been unmapped before this session.
 */
static bool rmx_cold_wait_pmif(u32 expected)
{
	u32 v;
	int rc;

	if ((readl(rr.infra + 0x90) & BIT(1)) || !readl(rmx_pmif))
		return false;
	rc = readl_poll_timeout(rmx_pmif + 0xca8, v, v == ~0U || !(v & BIT(15)) ||
				((v >> 1) & 7) == expected, 5, 1000);
	return !rc && v != ~0U && (v & BIT(15));
}

static bool rmx_board_read_pmic(u32 reg, u32 *value)
{
	u32 v;

	lockdep_assert_held(&rmx_ro_lock);
	if (reg & 1 || reg > 0x204e || !rmx_cold_wait_pmif(0))
		return false;
	writel(reg, rmx_pmif + 0xc80);
	if (!rmx_cold_wait_pmif(6))
		return false;
	v = readl(rmx_pmif + 0xc94) & 0xffff;
	writel(1, rmx_pmif + 0xca4);
	if (!rmx_cold_wait_pmif(0) || v == 0xffff)
		return false;
	*value = v;
	return true;
}

static bool rmx_board_off(u32 i)
{
	struct rmx_cold *c = &rmx_board;
	u32 v;

	return i < 3 && c->phase == 1 && !c->line && c->boot_hci == 1 &&
	       !(c->boot_rails & BIT(i)) && (c->bias.missing & BIT(i)) &&
	       !(c->pm_write & BIT(i)) && (c->boot_gates & C_BRANCH) == C_BRANCH &&
	       rmx_cold_gates(c) == c->boot_gates && rmx_cold_mux(c) == c->boot_mux &&
	       !rmx_cold_rst(c) && rmx_board_read_pmic(0x50, &v) && v == 1 &&
	       rmx_board_read_pmic(0xa20, &v) && (v & BIT(8)) &&
	       rmx_board_read_pmic(rmx_ldo_ctl[i] + 6, &v) && v == 0x8000 &&
	       rmx_board_read_pmic(rmx_ldo_ctl[i], &v) && !(v & 3) &&
	       rmx_board_read_pmic(rmx_ldo_ctl[i] + 4, &v) && !(v & 1) &&
	       rmx_board_read_pmic(0x98c, &v) && rmx_pg_mask(v) == (c->pre.da | c->pm_write);
}

/* This is the only SWINF2 write site. No PMIF reset or VLD cancellation
 * on a timeout. All callers have fixed P-variant destinations and data.
 */
static bool rmx_board_commit(u32 reg, u32 value)
{
	lockdep_assert_held(&rmx_ro_lock);
	if (rmx_board.phase != 1 || rmx_board.boot_hci != 1 ||
	    (reg != 0x1cbe && reg != 0x1d9a && reg != 0x1c64 &&
	     reg != 0x1b4e && reg != 0x2024 && reg != 0x1fc0 &&
	     reg != MT6359P_TMA_KEY_ADDR) || value > 0xffff || !rmx_cold_wait_pmif(0))
		return false;
	writel(value, rmx_pmif + 0xc84);
	writel(BIT(29) | reg, rmx_pmif + 0xc80);
	udelay(20);
	return rmx_cold_wait_pmif(0);
}

/* Match the MT6359P regulator driver for VM_MODE=1. Restrict the
 * protected window to one write and always attempt to close it, even
 * when a transfer fails. No live voltage or inactive ELR changes.
 */
static bool rmx_board_set_off(u32 i, u32 old_code)
{
	struct rmx_bias *b = &rmx_board.bias;
	u32 shift, reg, old, next, v, n;
	bool ok;

	if (!rmx_board_off(i) || !(b->program & BIT(i)) || (b->confirmed & BIT(i)))
		return false;
	shift = i ? 8 : 0;
	reg = rmx_ldo_sel[i];
	if (!rmx_board_read_pmic(reg, &old) || ((old >> shift) & 15) != old_code ||
	    old_code == rmx_ldo_code(i))
		return false;
	next = (old & ~(15U << shift)) | (rmx_ldo_code(i) << shift);
	if (i) {
		ok = rmx_board_commit(reg, next);
	} else {
		if (b->unlock || !rmx_board_read_pmic(MT6359P_TMA_KEY_ADDR, &v) || v)
			return false;
		b->unlock = 1;
		ok = rmx_board_commit(MT6359P_TMA_KEY_ADDR, TMA_KEY) &&
		     rmx_board_commit(reg, next);
		for (n = 0; n < 2; n++) {
			if (rmx_board_commit(MT6359P_TMA_KEY_ADDR, 0) &&
			    rmx_board_read_pmic(MT6359P_TMA_KEY_ADDR, &v) && !v) {
				b->relock = 1;
				break;
			}
			ok = false;
		}
		if (!b->relock)
			return false;
	}
	return ok && rmx_board_read_pmic(reg, &v) && v == next && rmx_board_off(i);
}

static bool rmx_board_enable(u32 reg, u32 old)
{
	u32 i, v;

	for (i = 0; i < 3; i++)
		if (reg == rmx_ldo_ctl[i])
			break;
	return rmx_board_off(i) && !(old & 3) &&
	       rmx_board_read_pmic(rmx_ldo_sel[i], &v) &&
	       ((v >> (i ? 8 : 0)) & 15) == rmx_ldo_code(i) &&
	       rmx_board_read_pmic(reg, &v) && v == old && rmx_board_commit(reg, old | 1) &&
	       rmx_board_read_pmic(reg, &v) && v == (old | 1);
}

static const struct rmx_power_io rmx_physical_power = {
	.read = rmx_sys_read, .write = rmx_sys_write, .delay = rmx_mtk_delay,
	.pmic = rmx_board_read_pmic, .enable = rmx_board_enable,
	.set_off = rmx_board_set_off,
};

static bool rmx_phy_safe(void)
{
	struct rmx_link *s = &rmx_mtk;

	if (rmx_board.line || s->line || s->ready || s->start || rr.owned ||
	    !rmx_power() || rmx_cold_rst(&rmx_board))
		return false;
	if (rmx_board.phase == 3 && s->phase == 2 && s->before_ce)
		return rmx_mtk_snapshot(s, rr.io.ie, rr.io.pending);
	return rmx_board.phase == 9 && s->phase == 7 && s->disabled && s->pin && s->pulse &&
	       s->after_ce == 1 && !(s->down & 1) && (s->down & 8) &&
	       rmx_mtk_idle(s, false) && rmx_readl(RMX_CS) == s->down;
}

static u32 rmx_phy_read(u32 reg)
{
	return readl(rmx_mphy + reg);
}

static void rmx_phy_write(u32 reg, u32 value)
{
	writel(value, rmx_mphy + reg);
}

static const struct rmx_phy_io rmx_physical_phy = {
	.safe = rmx_phy_safe, .read = rmx_phy_read, .write = rmx_phy_write,
};

static bool rmx_board_survey(struct rmx_link *s)
{
	struct device *dev = &rr.pdev->dev;
	struct rmx_cold *c = &rmx_board;
	u32 again;

	BUILD_BUG_ON(MT6359P_RG_LDO_VEMC_EN_ADDR != 0x1cbe ||
		     MT6359P_RG_LDO_VEMC_VOSEL_0_ADDR + 2 != 0x1b4e ||
		     MT6359P_RG_VUFS_VOSEL_ADDR != 0x2024 ||
		     MT6359P_RG_VA12_VOSEL_ADDR != 0x1fc0 ||
		     MT6359P_RG_VA09_VOSEL_ADDR != 0x204e ||
		     MT6359P_VM_MODE_ADDR != 0x50 || MT6359P_TMA_KEY_ADDR != 0x3a8 ||
		     MT6359P_RG_LDO_VUFS_EN_ADDR != 0x1d9a ||
		     MT6359P_RG_LDO_VA12_EN_ADDR != 0x1c64 ||
		     MT6359P_RG_LDO_VA09_EN_ADDR != 0x1c40 ||
		     MT6359P_DA_VEMC_B_EN_ADDR != 0x1cc2 ||
		     MT6359P_DA_VUFS_B_EN_ADDR != 0x1d9e ||
		     MT6359P_DA_VA12_B_EN_ADDR != 0x1c68 ||
		     MT6359P_DA_VA09_B_EN_ADDR != 0x1c44);
	rmx_pmif = devm_ioremap(dev, 0x10026000, SZ_4K);
	rmx_mphy = devm_ioremap(dev, 0x11fa0000, 0xc000);
	if (!rmx_pmif || !rmx_mphy || !rmx_cold_prepare(c) || !rmx_mtk_inspect(s))
		return false;
	/* Observed at boot: require exact stability. Unobserved: accept
	 * only an inactive controller and no firmware queue activity.
	 */
	if (c->boot_hci == 8) {
		if (rmx_early_ce != s->before_ce || rmx_early_cs != s->before_cs ||
		    rmx_early_ref != s->before_ref || rmx_early_lists != s->running)
			return false;
	} else if (s->before_ce || s->running || s->io->ie || s->io->pending) {
		return false;
	}
	if (s->before_ce && (!rmx_phy_sample(&rmx_physical_phy, &c->phy.initial) ||
			    !rmx_phy_sample(&rmx_physical_phy, &again) || again != c->phy.initial))
		return false;
	return true;
}

static bool rmx_board_cycle(void)
{
	struct rmx_link *s = &rmx_mtk;

	return s->phase == 5 && s->disabled && !s->low_rc && !s->ready && !rr.owned &&
	       rmx_mtk_base(&rr.io) && !rmx_readl(RMX_CE) && !rmx_readl(RMX_TRS) &&
	       !rmx_readl(RMX_MRS) && !rmx_readl(RMX_IE) && rmx_cold_cycle(&rmx_board);
}

static bool rmx_board_tune(void)
{
	struct rmx_cold *c = &rmx_board;

	if (c->phase != 8 || c->line || c->checkpoints != 7 || !c->restored ||
	    !rmx_power() || rmx_mtk.on_rc || rmx_readl(RMX_REF) != 3)
		return false;
	c->ref_on = 1;
	c->phase = 9;
	if (!rmx_phy_program(&rmx_physical_phy, &c->phy))
		return rmx_cold_error(c, __LINE__);
	c->complete = 1;
	c->phase = 10;
	return true;
}

/* Read-only cached data. Never expose DMA bases or a register access
 * method. Reading this during a stopped clock interval does no bus I/O.
 */
static ssize_t rmx_cold_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	struct rmx_cold *c = &rmx_board;
	int n = sysfs_emit(buf, "RMXCOLD1");

#define CC_OUT(key, val) n += sysfs_emit_at(buf, n, " " #key "=%u", (u32)READ_ONCE(val))
#define CC(key) CC_OUT(key, c->key)
#define CP(key) CC_OUT(key, c->phy.key)
	CC(phase); CC(line); CC(boot_gates); CC(boot_mux); CC(boot_rails); CC(boot_hci);
	CC(boot_supply); CC(pm_bad); CC(pm_write); CC(samples); CC(pll); CC(pcw); CC(pll_start);
	CC(first_gates); CC(first_mux); CC(rst_before); CC(asserted); CC(held); CC(released);
	CC(gates_off); CC(mux_slow); CC(mux_off); CC(gates_on); CC(mux_on); CC(clock_writes);
	CC(restored); CC(rollback); CC(ref_on); CC(complete); CC(checkpoints);
	CC_OUT(pre_da, c->pre.da); CC_OUT(pre_en, c->pre.enabled); CC_OUT(pre_lp, c->pre.lp);
	CC_OUT(da, c->active.da); CC_OUT(en, c->active.enabled); CC_OUT(lp, c->active.lp);
	CC_OUT(sel, c->active.selectors); CC_OUT(trap, c->active.trap); CC_OUT(ext, c->active.ext);
	CP(initial); CP(after_reset); CP(final); CP(written); CP(verified); CP(changed);
	CP(trim); CP(tx0); CP(tx1); CP(alt0); CP(alt1); CP(failed);
#undef CP
#undef CC
#undef CC_OUT
	return n + sysfs_emit_at(buf, n, "\n");
}
static struct kobj_attribute rmx_cold_attr = __ATTR_RO(rmx_cold);

static ssize_t rmx_source_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	struct rmx_source *s = &rmx_board.src;
	int n = sysfs_emit(buf, "RMXSRC1");

#define SRC_VAL(key, val) n += sysfs_emit_at(buf, n, " " #key "=%u", (u32)READ_ONCE(s->val))
#define SRC(key) SRC_VAL(key, key)
	SRC(main_con); SRC(main_pcw); SRC(main_pwr); SRC(khz); SRC(users);
	SRC(target); SRC(initial); SRC(selected); SRC(pg); SRC(oc);
	SRC_VAL(op0, op[0]); SRC_VAL(op1, op[1]); SRC_VAL(op2, op[2]); SRC_VAL(op3, op[3]);
	SRC_VAL(cfg0, cfg[0]); SRC_VAL(cfg1, cfg[1]); SRC_VAL(cfg2, cfg[2]); SRC_VAL(cfg3, cfg[3]);
	SRC(votes); SRC(checked);
	SRC_VAL(raw0, raw[0]); SRC_VAL(raw1, raw[1]); SRC_VAL(raw2, raw[2]);
	SRC_VAL(freq0, measured[0]); SRC_VAL(freq1, measured[1]); SRC_VAL(freq2, measured[2]);
	SRC(meter); SRC(restored);
#undef SRC
#undef SRC_VAL
	return n + sysfs_emit_at(buf, n, "\n");
}
static struct kobj_attribute rmx_source_attr = __ATTR_RO(rmx_source);

static ssize_t rmx_bias_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	struct rmx_bias *b = &rmx_board.bias;
	int n = sysfs_emit(buf, "RMXBIAS1 pre_sel=%u", READ_ONCE(rmx_board.pre.selectors));

#define BIAS(key) n += sysfs_emit_at(buf, n, " " #key "=%u", READ_ONCE(b->key))
	BIAS(pg_before); BIAS(pg_after); BIAS(missing); BIAS(program); BIAS(confirmed);
	BIAS(enabled); BIAS(settled); BIAS(unlock); BIAS(relock); BIAS(order); BIAS(oc); BIAS(owners);
#undef BIAS
	n += sysfs_emit_at(buf, n, " park_raw=%u park_khz=%u",
			   READ_ONCE(rmx_board.src.raw[3]), READ_ONCE(rmx_board.src.measured[3]));
	return n + sysfs_emit_at(buf, n, "\n");
}
static struct kobj_attribute rmx_bias_attr = __ATTR_RO(rmx_bias);

int __init rmx_cold_bind(u32 gates, u32 mux, u32 rails, u32 state, u32 supply,
			 u32 ce, u32 cs, u32 ref, u32 running);
int __init rmx_cold_bind(u32 gates, u32 mux, u32 rails, u32 state, u32 supply,
			 u32 ce, u32 cs, u32 ref, u32 running)
{
	int rc;

	if (rmx_board.hw)
		return -EBUSY;
	rmx_board.hw = &rmx_physical_power;
	rmx_board.boot_gates = gates;
	rmx_board.boot_mux = mux;
	rmx_board.boot_rails = rails;
	rmx_board.boot_hci = state;
	rmx_board.boot_supply = supply;
	rmx_early_ce = ce;
	rmx_early_cs = cs;
	rmx_early_ref = ref;
	rmx_early_lists = running;
	rc = sysfs_create_file(kernel_kobj, &rmx_source_attr.attr);
	if (!rc)
		rc = sysfs_create_file(kernel_kobj, &rmx_bias_attr.attr);
	return rc ? rc : sysfs_create_file(kernel_kobj, &rmx_cold_attr.attr);
}
