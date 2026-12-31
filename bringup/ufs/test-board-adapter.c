// SPDX-License-Identifier: GPL-2.0-only
/* The kernel's physical adapter runs unmodified over fake banks in this process.
 * No physical mappings, media, UFS devices, USB connections or PMIC accesses.
 */
#include <errno.h>
#include <sys/types.h>
#include "cold-fixture.h"
typedef uint16_t u16;
#define __init
#define __iomem
#define CONFIG_RMX_UFS_MTK_PM 1
#define BIT(n) (1U << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define GENMASK(hi, lo) ((~0U << (lo)) & (~0U >> (31 - (hi))))
#define FIELD_GET(mask, v) (((v) & (mask)) >> __builtin_ctz(mask))
#define pr_info(...) ((void)0)
#define SZ_4K 4096
#define READ_ONCE(x) (x)
#define BUILD_BUG_ON(expr) _Static_assert(!(expr), "register map")
#define IS_ENABLED(x) (x)
#define lockdep_assert_held(x) ((void)0)
#define sysfs_emit(p, ...) snprintf((p), 4096, __VA_ARGS__)
#define sysfs_emit_at(p, n, ...) snprintf((p) + (n), 4096 - (n), __VA_ARGS__)
#define __ATTR_RO(x) { 0 }
#define sysfs_create_file(k, a) ((void)(a), 0)
#define rmx_mtk link_state
#define rmx_mtk_delay delay
#define udelay delay
#define readl_poll_timeout(addr, v, cond, wait, limit)                                             \
	({                                                                                         \
		unsigned _n = 0;                                                                   \
		int _rc = -1;                                                                      \
		do {                                                                               \
			(v) = readl(addr);                                                         \
			if (cond) {                                                                \
				_rc = 0;                                                           \
				break;                                                             \
			}                                                                          \
		} while (++_n < (limit) / (wait));                                                 \
		_rc;                                                                               \
	})
struct kobject {
	int dummy;
};
struct kobj_attribute {
	int attr;
};
struct device {
	int dummy;
};
static struct platform_device {
	struct device dev;
} fake;
static struct {
	struct platform_device *pdev;
	struct rmx_handoff io;
	void *infra, *top, *pll;
	bool owned;
} rr = { .pdev = &fake, .infra = banks[0], .top = banks[1], .pll = banks[2] };
static unsigned char port[4096];
static u32 fsm, target, staged, read_count, cleared, mapped, observed, emitted, write_mask;
static u32 meter_fault, meter_starts, meter_busy, meter_writes;
static u32 active_parent;
static bool use_main;
static bool program_missing;
static u32 pm_commands, lost_write, pm_log[16], program_mask, pg_fail;
static u32 readl(void *);
static void writel(u32, void *);
static void *devm_ioremap(struct device *dev, u32 offset, u32 size)
{
	assert(dev == &fake.dev);
	if (offset == 0x10026000 && size == 4096)
		return port;
	assert(offset == 0x11fa0000 && size == sizeof(mp));
	return mp;
}

static struct rmx_cold rmx_board;
#include "real-power.h"
static u32 first_visible_fault;

static u32 rmx_readl(u32 offset)
{
	assert(rmx_power() && !I(0x138) && !I(0x148));
	/* A hidden HCI cannot be sampled while gated. Inject unexpected
	 * state at the first legal observation, before any HCI write. */
	if (first_visible_fault) {
		assert(!writes && !mp_count && !dispatch_count);
		R(first_visible_fault) = 1;
		first_visible_fault = 0;
	}
	return rd(offset);
}

#include "handoff-policy.h"
#include "host-policy.h"
#include "mt6885-platform.h"

static void *ioremap(u32 base, u32 size)
{
	switch (base) {
	case 0x10001000:
		assert(size == SZ_4K);
		return rr.infra;
	case 0x10000000:
		assert(size == SZ_4K);
		return rr.top;
	case 0x1000c000:
		assert(size == 0xe00);
		return rr.pll;
	case 0x11270000:
		assert(!mapped && size == SZ_4K && rmx_power());
		mapped = 1;
		return regs;
	default:
		assert(false);
		return NULL;
	}
}

static void iounmap(void *base)
{
	if (base == regs) {
		assert(mapped);
		mapped = 0;
	} else
		assert(base == rr.infra || base == rr.top || base == rr.pll);
}

static bool rmx_ufs_fdt_ok, rmx_mtu3_allowed;
static u32 rmx_port_path, rmx_port_ready, registered;
static struct rmx_ufs_sample rmx_ufs_boot;
static struct rmx_hci_sample rmx_hci_boot;

static int rmx_ro_fixed_vcc(void)
{
	return 0;
}

static int rmx_ro_register(u32 cap)
{
	assert(!registered && cap == 0x3587071f && rmx_board.hw == &rmx_physical_power);
	registered = 1;
	return 0;
}

#include "early-board.h"

static u32 readl(void *p)
{
	uintptr_t q = (uintptr_t)p;
	if (q - (uintptr_t)regs < sizeof(regs)) {
		assert(mapped);
		observed++;
		return rmx_readl(q - (uintptr_t)regs);
	}
	if (p == port)
		return 1;
	if (p == port + 0xca8)
		return fsm;
	if (p == port + 0xc94) {
		assert(fsm == 0x800c);
		if (read_count == fail_pm)
			return 0xffff;
		return pm[target];
	}
	if (p == &T(0x220) && (T(0x220) & 16)) {
		if (meter_fault == 1 || meter_busy++ == 0)
			return T(0x220);
		T(0x220) = 0x1000;
	}
	for (u32 i = 0; i < 3; i++)
		if (q - (uintptr_t)banks[i] < sizeof(banks[i]))
			return peek(i, q - (uintptr_t)banks[i]);
	assert(q - (uintptr_t)mp < sizeof(mp) && !(q & 3));
	assert(rmx_power() && !I(0x138) && !I(0x148));
	assert((rmx_board.phase == 3 && R(RMX_CE)) || (rmx_board.phase == 9 && phy_ok()));
	return MP(q - (uintptr_t)mp);
}

static void writel(u32 val, void *p)
{
	uintptr_t q = (uintptr_t)p;
	c.phase = rmx_board.phase;
	if (p == &T(0x17c) || p == &T(0x140) || p == &T(0x220)) {
		assert(use_main && !(T(0xd0) & C_PDN));
		if (rmx_board.phase == 7)
			assert(I(0x138) == 0x8000 && I(0x148) == 0x280 &&
			       (I(0xac) & C_CG2) == C_CG2 && (I(0xc8) & C_CG3));
		else
			assert(rmx_power() && !I(0x138) && !I(0x148));
		meter_writes++;
		if (p == &T(0x17c))
			assert(val == 0x34008002 || val == 0x3400b301);
		if (p == &T(0x140))
			assert(val == 0x1023456 || val == 0x3023456);
		if (p == &T(0x220)) {
			assert(val == 0 || val == 0x1000 || val == 0x1010);
			if (val == 0x1010) {
				assert(T(0x220) == 0x1000 && T(0x17c) == 0x3400b301 &&
				       T(0x140) == 0x3023456);
				meter_starts++;
				meter_busy = 0;
				if (meter_fault == 2 || (meter_fault == 3 && meter_starts == 1))
					val = 0x1000;
				T(0x224) = meter_fault == 4	? 1640
					   : active_parent == 4 ? 1792
					   : active_parent == 6 ? 1890
					   : active_parent == 0 ? 256
								: 0;
			}
		}
		*(u32 *)p = val;
		return;
	}
	for (u32 i = 0; i < 3; i++)
		if (q - (uintptr_t)banks[i] < sizeof(banks[i])) {
			/* The frequency counter observes a different latch from CLK_CFG.
			 * Ignore the update if PDN is asserted, or simulate one lost strobe. */
			if (p == &T(8) && val == C_UPD && !(T(0xd0) & C_PDN) &&
			    !(meter_fault == 5 && rmx_board.phase == 7 && !rmx_board.rollback))
				active_parent = (T(0xd0) >> 16) & 7;
			poke(i, q - (uintptr_t)banks[i], val);
			return;
		}
	if (q - (uintptr_t)mp < sizeof(mp)) {
		assert(rmx_board.phase == 9 && rmx_power());
		phy_write(q - (uintptr_t)mp, val);
		return;
	}
	if (p == port + 0xca4) {
		assert(val == 1 && fsm == 0x800c && !staged);
		fsm = 0x8000;
		cleared++;
		return;
	}
	assert(fsm == 0x8000);
	if (p == port + 0xc84) {
		assert(!staged && val < 65536);
		staged = val + 1;
		return;
	}
	assert(p == port + 0xc80);
	target = val & 0xffff;
	assert(!(target & 1) && target <= 0x204e);
	if (val & BIT(29)) {
		u32 value = staged - 1;
		assert(val == (target | BIT(29)) && staged && !R(RMX_CE) && rmx_board.phase == 1 &&
		       (rmx_board.boot_gates & C_BRANCH) == C_BRANCH);
		assert(pm_commands < ARRAY_SIZE(pm_log));
		pm_log[pm_commands++] = target;
		staged = 0;
		if (pm_commands == lost_write)
			return;
		if (target == 0x3a8) {
			assert(program_missing && (value == 0x9ca6 || value == 0));
			assert(!pm[0x1cc2] && !pm[0x1cbe]);
			pm[target] = value;
		} else if (target == 0x1b4e || target == 0x2024 || target == 0x1fc0) {
			u32 i = target == 0x1b4e ? 0 : target == 0x2024 ? 1 : 2;
			u32 shift = i ? 8 : 0, code = i == 0 ? 8 : i == 1 ? 12 : 6;
			assert(program_missing && !pm[rmx_ldo_ctl[i]] && !pm[rmx_ldo_ctl[i] + 4]);
			assert(pm[rmx_ldo_ctl[i] + 6] == 0x8000 && !(program_mask & BIT(i)));
			assert(value == ((pm[target] & ~(15U << shift)) | (code << shift)));
			if (i || pm[0x3a8] == 0x9ca6) {
				pm[target] = value;
				program_mask |= BIT(i);
			}
		} else {
			assert(!pm[0x3a8] && value == 1 && enable(target, value - 1));
			write_mask |= (target == 0x1c64 ? 4U : target == 0x1d9a ? 2U : 1U);
			if (pg_fail)
				pm[0x98c] &= ~pg_fail;
		}
	} else {
		assert(val == target && !staged);
		read_count++;
		fsm = 0x800c;
	}
}

static const struct rmx_mtk_ops physical = {
	.delay = delay,
	.reset_pin = pin,
	.notify = notify,
	.hce_start = start,
	.dispatch = dispatch,
	.cold_cycle = rmx_board_cycle,
	.tune = rmx_board_tune,
};

static void record(u32 step)
{
	char buf[4096] = { 0 };
	assert(rmx_bias_show(NULL, NULL, buf) > 0 && !strncmp(buf, "RMXBIAS1 ", 9));
	if (program_missing)
		printf("%u %s", step, buf);
	assert(rmx_source_show(NULL, NULL, buf) > 0 && !strncmp(buf, "RMXSRC1 ", 8));
	if (use_main)
		printf("%u %s", step, buf);
	ssize_t n = rmx_cold_show(NULL, NULL, buf);
	assert(n > 0 && n < 2000 && n == (ssize_t)strlen(buf));
	printf("%u %s", step, buf);
	emitted++;
}

static void prepare(u32 missing, u32 gates, u32 mux, bool off)
{
	init(missing, gates, mux, off);
	memset(mp, 0, sizeof(mp));
	memset(&rmx_board, 0, sizeof(rmx_board));
	rmx_pmif = NULL;
	rmx_mphy = NULL;
	staged = read_count = cleared = mapped = observed = write_mask = 0;
	lost_write = pm_commands = program_mask = pg_fail = 0;
	fsm = 0x8000;
	io.cap = R(RMX_CAP) = 0x3587071f;
	io.power = rmx_power;
	io.rd = rmx_readl;
	rr.io = io;
	link_state.io = &rr.io;
	link_state.ops = &physical;
	/* Run the two original observers, including the PMIF read-only path.
	 * The first HCI map is only legal when all prerequisites passed.
	 */
	registered = 0;
	rmx_ufs_fdt_ok = rmx_mtu3_allowed = true;
	rmx_ufs_snapshot(port, 0x5930);
	rmx_hci_snapshot(port, &rmx_ufs_boot);
	assert(rmx_ufs_boot.state == RMX_UFS_SAMPLED && rmx_ufs_boot.rails == (15 ^ missing) &&
	       rmx_ufs_boot.gated == gates && rmx_ufs_boot.mux == mux);
	assert(!mapped && observed == (rmx_hci_boot.state == RMX_HCI_SAMPLED ? 18U : 0U));
	rmx_port_path = 2;
	rmx_port_ready = 0;
	assert(rmx_ro_admit() == -ENODEV && !registered && !rmx_board.hw);
	rmx_port_ready = 1;
	assert(!rmx_ro_admit() && registered);
	assert(rmx_cold_bind(0, 0, 0, 0, 0, 0, 0, 0, 0) == -EBUSY);
	assert(!mp_count && !pm_en && !nwrite && !writes);
	if (use_main) {
		meter_fault = meter_starts = meter_busy = meter_writes = 0;
		active_parent = mux & 128 ? 0 : (mux & 7);
		T(0x17c) = 0x34008002;
		T(0x140) = 0x1023456;
		P(0x340) = 0x101;
		P(0x344) = 0x150000;
		P(0x34c) = 1;
		T(0x70) = 3U << 24;
		T(0x80) = (4U << 16) | (2U << 8);
		for (u32 i = 0; i < 4; i++) {
			pm[rmx_ldo_ctl[i] + 6] = 0x8000 | (i == 3 ? 0x80 : 0);
			pm[rmx_ldo_ctl[i] + 12] = i;
		}
		if (off)
			P(0x354) = 0;
	}
	if (program_missing) {
		if (missing & 1)
			pm[0x1b4e] = 0x5000;
		if (missing & 2)
			pm[0x2024] = 0x4021;
		if (missing & 4)
			pm[0x1fc0] = 0x1020;
	}
}

static void exercise(u32 missing, u32 gates, u32 mux, bool off)
{
	struct rmx_link *s = &link_state;
	struct rmx_init_seq m = { 0 };
	prepare(missing, gates, mux, off);
	record(1);
	assert(rmx_board_survey(s));
	assert(write_mask == missing && rmx_board.pm_write == missing &&
	       rmx_board.pll_start == (off && !use_main) && !mp_count && !dispatch_count);
	record(2);
	assert(rmx_mtk_reset(s) && rmx_mtk_startup(s) && rmx_mtk_lists(s));
	assert(handshake(&m, false));
	s->phase = 16;
	assert(rmx_mtk_fast(s));
	for (u32 i = 3; i <= 9; i++) {
		if (i == 7 || i == 8)
			continue;
		if (i < 9) {
			assert(rmx_mtk_sleep(s) && !R(RMX_REF));
			assert(rmx_mtk_wake(s) && R(RMX_REF) == 3);
		}
		assert(rmx_cold_check(&rmx_board, i));
		record(i);
	}
	assert(rmx_board.complete && rmx_board.checkpoints == 0x27f && rmx_board.samples == 11);
	assert(rmx_board.pm_write == missing && mp_count == 22 && s->cycles == 4 && s->gear == 3);
	assert(read_count == cleared && fsm == 0x8000 && !staged && write_mask == missing);
	assert(program_mask == (program_missing ? missing : 0) && !pm[0x3a8] && pm[0x1b4c] == 10);
	assert(rmx_board.bias.confirmed == program_mask && rmx_board.bias.settled == missing);
	assert(rmx_board.bias.pg_before == (15U ^ missing) && rmx_board.bias.pg_after == 15);
	if (use_main) {
		struct rmx_source *s = &rmx_board.src;
		assert(s->target == 4 && s->selected == 4 && s->users == 7 && s->khz == 182000);
		assert(s->votes == 8 && s->pg == 15 && !s->oc && s->checked == 0x27f);
		assert(s->meter == 15 && s->restored == 15 && meter_starts == 4);
		assert(s->raw[3] == 256 && s->measured[3] == 26000 && active_parent == 4);
		assert(s->measured[2] == 182000 && s->measured[1] == 182000);
		assert(P(0x354) == (off ? 0U : C_PLL_CON1) &&
		       rmx_cold_pll(&rmx_board) == (off ? 4U : 3U));
		assert(!T(0x220) && T(0x140) == 0x1023456 && T(0x17c) == 0x34008002);
	}
}

static void main_faults(void)
{
	for (u32 i = 1; i <= 4; i++) {
		prepare(0, 0, 6, false);
		meter_fault = i;
		assert(rmx_board_survey(&link_state) == (i == 3));
		assert(!T(0x220) && T(0x140) == 0x1023456 && T(0x17c) == 0x34008002);
		assert(!writes && !mp_count && !dispatch_count && !nwrite &&
		       meter_starts == (i == 2 || i == 3 ? 2U : 1U));
	}
	prepare(0, 0, 6, false);
	T(0x220) = 0x1000;
	assert(!rmx_board_survey(&link_state) && !meter_writes && T(0x220) == 0x1000);
	prepare(0, 0, 6, false);
	P(0x344) = 0x1b0000;
	assert(!rmx_board_survey(&link_state) && !meter_writes && !nwrite);
	for (u32 i = 0; i < 4; i++) {
		prepare(0, 0, 6, false);
		assert(rmx_board_survey(&link_state));
		if (!i)
			P(0x344)++;
		else if (i == 1)
			pm[0x98c] ^= 16;
		else if (i == 2)
			pm[0x1cc4] ^= 1;
		else
			pm[0x1fa0] ^= 256;
		assert(!rmx_mtk_reset(&link_state) && !nwrite && !mp_count && !dispatch_count &&
		       high == low);
	}
	prepare(0, 0, 6, false);
	assert(rmx_board_survey(&link_state));
	meter_fault = 4;
	assert(!rmx_mtk_reset(&link_state) && low && high && !mp_count && !dispatch_count &&
	       rmx_board.src.restored == 9 && rmx_board.src.meter == 1);
	prepare(0, 0, 6, false);
	assert(rmx_board_survey(&link_state));
	meter_fault = 5;
	assert(!rmx_mtk_reset(&link_state) && low && high && !mp_count && !dispatch_count &&
	       rmx_board.src.measured[1] == 26000 && rmx_board.src.restored == 11 &&
	       rmx_board.src.meter == 9 && rmx_board.rollback && active_parent == 6);
	prepare(0, 0, 6, false);
	assert(rmx_board_survey(&link_state) && rmx_mtk_reset(&link_state));
	P(0x350) = P(0x354) = P(0x35c) = 0;
	assert(rmx_power());
	P(0x344)++;
	assert(!rmx_power());
}

static void bias_faults(void)
{
	const u32 order[] = { 0x1fc0, 0x1c64, 0x2024, 0x1d9a, 0x3a8, 0x1b4e, 0x3a8, 0x1cbe };
	const u32 oc[] = { 0x1fa0, 0x2026, 0x1fb4, 0x2032 };

	prepare(7, C_BRANCH, 128, true);
	u32 first = read_count;
	assert(rmx_board_survey(&link_state));
	u32 calls = read_count - first;
	assert(pm_commands == ARRAY_SIZE(order) && !memcmp(pm_log, order, sizeof(order)));
	assert(rmx_board.bias.order == 0x421 && program_mask == 7 && write_mask == 7);
	for (u32 i = 1; i <= calls; i++) {
		prepare(7, C_BRANCH, 128, true);
		fail_pm = read_count + i;
		assert(!rmx_board_survey(&link_state) && !writes && !mp_count && !dispatch_count &&
		       !low && !high && read_count == cleared && !staged && !pm[0x3a8]);
	}
	for (u32 i = 1; i <= ARRAY_SIZE(order); i++) {
		prepare(7, C_BRANCH, 128, true);
		lost_write = i;
		assert(!rmx_board_survey(&link_state) && !pm[0x3a8] && !(write_mask & 1) &&
		       !nwrite && !mp_count && !dispatch_count && !low && !high);
	}
	for (u32 i = 0; i < 4; i++) {
		prepare(7, C_BRANCH, 128, true);
		pm[oc[i]] = 1U << (!i ? 8 : i == 1 ? 7 : 6);
		assert(!rmx_board_survey(&link_state) && !pm_commands && !nwrite);
		prepare(0, 0, 6, false);
		pm[rmx_ldo_sel[i]] ^= 1U << (i ? 8 : 0);
		assert(!rmx_board_survey(&link_state) && !pm_commands && !nwrite);
	}
	for (u32 i = 0; i < 3; i++) {
		for (u32 bit = 0; bit < 16; bit++) {
			prepare(7, C_BRANCH, 128, true);
			pm[rmx_ldo_ctl[i] + 6] ^= BIT(bit);
			assert(!rmx_board_survey(&link_state) && !pm_commands && !nwrite);
		}
		prepare(7, C_BRANCH, 128, true);
		pg_fail = BIT(i == 0 ? 4 : i == 1 ? 6 : 11);
		assert(!rmx_board_survey(&link_state) && !nwrite && !pm[0x3a8] &&
		       write_mask == (7U & (7U << i)));
	}
	prepare(1, C_BRANCH, 128, true);
	pm[0x3a8] = 1;
	assert(!rmx_board_survey(&link_state) && !pm_commands && !nwrite);
	prepare(1, C_SYS, 128, true);
	assert(!rmx_board_survey(&link_state) && !pm_commands && !nwrite);
	prepare(1, C_BRANCH, 128, true);
	pm[0x98c] |= 16;
	assert(!rmx_board_survey(&link_state) && !pm_commands && !nwrite);
	printf("selector-read-faults %u\n", calls);
}

int main(int argc, char **argv)
{
	const u32 gates[] = { 0x800, 0x1000, 0x2000, 0x10000000, 0x20000000, 0x40000000, 32 };
	if (argc == 2) {
		program_missing = !strcmp(argv[1], "--selectors");
		assert(program_missing || !strcmp(argv[1], "--mainpll"));
		use_main = true;
	}
	for (u32 i = 0; i < 128; i++) {
		u32 mask = 0;
		for (u32 j = 0; j < 7; j++)
			if (i & BIT(j))
				mask |= gates[j];
		exercise(0, mask, 6, false);
	}
	for (u32 i = 0; i < 8; i++)
		for (u32 j = 0; j < 14; j++)
			exercise(i, 0x50003820U, (j % 7) + (j / 7) * 128, true);
	assert(emitted == 240 * 7);
	if (program_missing) {
		bias_faults();
		return 0;
	}
	if (use_main) {
		main_faults();
		return 0;
	}
	prepare(7, C_BRANCH, 128, true);
	T(0x80) = 1U << 8;
	assert(!rmx_board_survey(&link_state) && !pm_en && !nwrite && !dispatch_count);
	for (u32 i = 0; i < 4; i++) {
		prepare(0, 0x50003820, 6, false);
		u32 bad[] = { RMX_CE, RMX_IE, RMX_IS, RMX_TDB };
		first_visible_fault = bad[i];
		assert(!rmx_board_survey(&link_state) && !dispatch_count && !mp_count &&
		       !first_visible_fault && !writes && !low && !high);
	}
	prepare(0, 0, 6, false);
	R(RMX_CS) = 15;
	assert(!rmx_board_survey(&link_state) && !dispatch_count && !nwrite);
	/* Fail every read in the actual cold survey. An error may occur
	 * after an enable but must never lead to reset or UIC traffic.
	 */
	prepare(7, C_BRANCH, 128, true);
	u32 first = read_count;
	assert(rmx_board_survey(&link_state));
	u32 calls = read_count - first;
	for (u32 i = 1; i <= calls; i++) {
		prepare(7, C_BRANCH, 128, true);
		fail_pm = read_count + i;
		assert(!rmx_board_survey(&link_state) && !writes && !mp_count && !dispatch_count &&
		       !low && !high && read_count == cleared && !staged);
	}
	assert(calls == 137);
	printf("survey-read-faults %u\n", calls);
	return 0;
}
