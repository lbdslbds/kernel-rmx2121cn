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
	for (u32 i = 0; i < 3; i++)
		if (q - (uintptr_t)banks[i] < sizeof(banks[i])) {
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
		assert(!staged && val == 1);
		staged = val;
		return;
	}
	assert(p == port + 0xc80);
	target = val & 0xffff;
	assert(!(target & 1) && target <= 0x204e);
	if (val & BIT(29)) {
		assert(val == (target | BIT(29)) && staged && !R(RMX_CE));
		assert(enable(target, staged - 1));
		write_mask |= (target == 0x1c64 ? 4U : target == 0x1d9a ? 2U : 1U);
		staged = 0;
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
}

static void exercise(u32 missing, u32 gates, u32 mux, bool off)
{
	struct rmx_link *s = &link_state;
	struct rmx_init_seq m = { 0 };
	prepare(missing, gates, mux, off);
	record(1);
	assert(rmx_board_survey(s));
	assert(write_mask == missing && rmx_board.pm_write == missing &&
	       rmx_board.pll_start == off && !mp_count && !dispatch_count);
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
}

int main(void)
{
	const u32 gates[] = { 0x800, 0x1000, 0x2000, 0x10000000, 0x20000000, 0x40000000, 32 };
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
	assert(calls == 79);
	printf("survey-read-faults %u\n", calls);
	return 0;
}
