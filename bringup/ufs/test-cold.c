// SPDX-License-Identifier: GPL-2.0-only
/* Exercise physical sequencing with no phone, firmware, or raw device. */
#define CONFIG_RMX_UFS_COLD 1
#define main legacy_mtk_suite
#include "test-mtk.c"
#undef main
#include "mt6885-phy.h"
#include "mt6885-power.h"
#include "boot-origin.h"
#include "boot-port.h"

static struct rmx_cold c;
static u32 banks[3][1024], pm[0x2100], mp[0xc000 / 4];
static u32 nwrite, drop, npm, fail_pm, pm_en, reject_en, mp_count, corrupt, last_step;
#define I(x) banks[RMX_INFRA][(x) / 4]
#define T(x) banks[RMX_TOP][(x) / 4]
#define P(x) banks[RMX_APMIXED][(x) / 4]
#define MP(x) mp[(x) / 4]

static u32 peek(enum rmx_bank bank, u32 offset)
{
	assert(bank <= RMX_APMIXED && offset < 4096 && !(offset & 3));
	return banks[bank][offset / 4];
}

static void poke(enum rmx_bank bank, u32 offset, u32 v)
{
	assert(!R(RMX_TDB) && !R(RMX_MDB));
	if (c.phase >= 4)
		assert(low && !high && !R(RMX_CE) && !R(RMX_IE) && !R(RMX_TRS) && !R(RMX_MRS));
	if (++nwrite == drop)
		return;
	if (bank == RMX_APMIXED) {
		assert(c.phase == 2 && (I(0xac) & 0x50000800) == 0x50000800);
		assert((offset == 0x35c && (v == 3 || v == 1)) || (offset == 0x350 && v == 0x121));
		P(offset) = v;
	} else if (bank == RMX_TOP) {
		assert((offset == 8 && v == (1U << 19)) ||
		       (offset == 0xd8 && (v == 0x70000 || v == 0x800000)) ||
		       (offset == 0xd4 && (v == 0x60000 || v == 0x40000 || v == 0x800000)));
		if (offset == 0xd4) T(0xd0) |= v;
		if (offset == 0xd8) T(0xd0) &= ~v;
	} else {
		assert(bank == RMX_INFRA);
		switch (offset) {
		case 0xa4: assert(v == 0x50003800); I(0xac) |= v; break;
		case 0xa8: assert(v && !(v & ~0x50003800)); I(0xac) &= ~v; break;
		case 0xc0: assert(v == 32); I(0xc8) |= v; break;
		case 0xc4: assert(v == 32); I(0xc8) &= ~v; break;
		case 0x130: assert(v == 0x8000); I(0x138) |= v; hci_pulses++; break;
		case 0x134: assert(v == 0x8000); I(0x138) &= ~v; break;
		case 0x140:
			assert(v == 0x280);
			I(0x148) |= v;
			memset(mp, 0, sizeof(mp));
			MP(0x8030) = 0x75420000; MP(0x8130) = 0x55430000;
			break;
		case 0x144: assert(v == 0x80 || v == 0x200); I(0x148) &= ~v; break;
		default: assert(false);
		}
	}
}

static bool get_pm(u32 r, u32 *v)
{
	assert(r < 0x2100 && !(r & 1));
	*v = pm[r];
	return ++npm != fail_pm;
}

static bool enable(u32 r, u32 v)
{
	assert(c.phase == 1 && (r == 0x1cbe || r == 0x1d9a || r == 0x1c64));
	assert(!(v & 3) && v == pm[r] && !(pm[r + 4] & 1));
	if (++pm_en == reject_en) return false;
	pm[r] |= 1;
	pm[r + 4] = 1;
	pm[0x98c] |= r == 0x1cbe ? 16U : r == 0x1d9a ? 64U : 2048U;
	return true;
}

static const struct rmx_power_io hw = {peek, poke, get_pm, enable, delay, NULL};

static bool phy_ok(void)
{
	return powered && R(RMX_CE) == 1 && R(RMX_CS) == 14 && !R(RMX_TDB) &&
	       !R(RMX_MDB) && !R(RMX_TRS) && !R(RMX_MRS) && R(RMX_REF) == 3 &&
	       !I(0x138) && !I(0x148) && low && high && !startup_count && !dispatch_count;
}
static u32 phy_read(u32 r) { assert(phy_ok()); return MP(r); }
static void phy_write(u32 r, u32 v)
{
	assert(phy_ok());
	MP(r) = v ^ (++mp_count == corrupt);
}
static const struct rmx_phy_io phy_ops = {phy_ok, phy_read, phy_write};

static bool board_reset(void)
{
	assert(link_state.phase == 5 && link_state.disabled && low && !high);
	powered = false;
	if (!rmx_cold_cycle(&c)) return false;
	assert(c.restored && c.asserted == 0x8280 && c.held == c.asserted && !c.released &&
	       c.mux_off == 128 && c.gates_off == (0x50003820 | (c.boot_gates & 0x20000000)));
	powered = true;
	return true;
}

static bool tune(void)
{
	assert(link_state.phase == 7 && c.phase == 8 && notify_on == 1 && phy_ok());
	if (!rmx_phy_program(&phy_ops, &c.phy)) return false;
	c.complete++;
	return true;
}

static const struct rmx_mtk_ops full = {
	.delay = delay, .reset_pin = pin, .notify = notify, .hce_start = start, .dispatch = dispatch,
	.cold_cycle = board_reset, .tune = tune,
};

static void init(u32 missing, u32 gates, u32 mux, bool off)
{
	bool early = !missing && !gates && mux == 6 && !off;

	reset(early ? 0 : 3, 0);
	link_state.ops = &full;
	c = (struct rmx_cold){.hw = &hw, .boot_rails = 15 ^ missing, .boot_gates = gates,
			      .boot_mux = mux, .boot_hci = early ? 8 : 1, .boot_supply = early ? 7 : 0};
	nwrite = drop = npm = fail_pm = pm_en = reject_en = mp_count = corrupt = last_step = 0;
	memset(banks, 0, sizeof(banks));
	memset(pm, 0, sizeof(pm));
	T(0xd0) = 0x1460253 | (mux << 16);
	T(0xd0) = (T(0xd0) & ~0x870000U) | (mux << 16);
	I(0xac) = (gates & ~32U) | 0x80000002;
	I(0xc8) = (gates & 32) | 0x41;
	P(0x350) = off ? 0x120 : 0x121; P(0x354) = 0x031d89d8; P(0x35c) = off ? 2 : 1;
	pm[0x40e] = 0x5aa5; pm[8] = 0x5930; pm[0xa20] = 0x100;
	pm[0x50] = 1; pm[0x1b4c] = 10; pm[0x1b4e] = 8;
	pm[0x2024] = 12 << 8; pm[0x1fc0] = 6 << 8; pm[0x204e] = 2 << 8;
	for (u32 i = 0; i < 4; i++) {
		pm[rmx_ldo_ctl[i]] = pm[rmx_ldo_ctl[i] + 4] = !(missing & (1U << i));
		pm[rmx_ldo_ctl[i] + 6] = 0x8000;
		if (!(missing & (1U << i)))
			pm[0x98c] |= 1U << (i == 0 ? 4 : i == 1 ? 6 : 9 + i);
	}
}

static bool attempt(void)
{
	if (!rmx_cold_prepare(&c) || !run()) return false;
	assert(c.complete && mp_count == 22 && c.phy.trim == 0x5575 && c.phy.final == 0x3fffff &&
	       c.phy.changed && notify_on == 5 && startup_count == 1 && !c.line);
	assert((I(0xac) & ~0x20000000U) == 0x80000002 && I(0xc8) == 0x41);
	assert((T(0xd0) & ~0x870000U) == (0x1460253 & ~0x870000U) && c.mux_on == 6);
	for (u32 i = 3; i <= 9; i++) {
		if (i == 7 || i == 8) continue;
		last_step = i;
		if (!rmx_cold_check(&c, i)) return false;
	}
	return c.checkpoints == 0x27f && c.samples == 11;
}

static void check_origin(void)
{
#define ORIGIN(s) rmx_origin_parse(s, sizeof(s))
#define POWER "androidboot.bootreason=PowerKey"
	char buf[4097];

	assert(ORIGIN(POWER) == 1 && ORIGIN("x=y   " POWER "\t foo") == 1);
	assert(ORIGIN("androidboot.bootreason=reboot") == 2);
	assert(ORIGIN("androidboot.bootreason=rtc") == 3);
	assert(ORIGIN("androidboot.bootreason=usb") == 4);
	assert(ORIGIN("androidboot.bootreason=charger") == 5);
	assert(!ORIGIN(POWER " " POWER) && !ORIGIN("androidboot.bootreason= " POWER));
	assert(!ORIGIN("other" POWER) && !ORIGIN(POWER "X") && !ORIGIN("\" " POWER " \""));
	assert(!ORIGIN("x\0 " POWER) && !ORIGIN(POWER "\n") && !ORIGIN(POWER " \""));
	assert(!rmx_origin_parse(NULL, 42) && !rmx_origin_parse(POWER, -1));
	assert(!rmx_origin_parse(POWER, sizeof(POWER) - 1));
	memset(buf, ' ', sizeof(buf));
	memcpy(buf + 4096 - sizeof(POWER), POWER, sizeof(POWER));
	assert(rmx_origin_parse(buf, 4096) == 1 && !rmx_origin_parse(buf, 4097));
	puts("Boot origin: exact tokens, ambiguous inputs and bounds passed");
#undef POWER
#undef ORIGIN
}

static void check_port(void)
{
	u32 v[] = {
		0, 0x20180724, 0x10010000, 0x101, 0x10411021, 1, 0, 0, 0, 0, 0x4f,
		0x00a44400, 0x40801000, 0x00900442, 0x02000000, 0, 0x60000007,
	};
	u32 i, seen = 0;

	assert(rmx_port_parked(v, 17));
	assert(!rmx_port_parked(v, 16) && !rmx_port_parked(NULL, 17));
	for (i = 0; i < 17 * 32; i++) {
		v[i / 32] ^= 1U << (i % 32);
		assert(!rmx_port_parked(v, 17));
		v[i / 32] ^= 1U << (i % 32);
	}
	for (i = 0; i < RMX_PORT_TRIES; i++)
		assert(!rmx_port_cable(i & 1, &seen));
	assert(rmx_port_cable(0xffff, &seen) == -1);
	seen = 0;
	assert(!rmx_port_cable(0x81, &seen));
	assert(rmx_port_cable(0x81, &seen) == 1);
	assert(rmx_port_cable(1, &seen) == -1);
	assert(rmx_port_awake(0x10411020, 0, 0, 0x48, 0x501, 1));
	assert(!rmx_port_awake(1, 0, 0, 0, 0x501, 1));
	assert(!rmx_port_awake(0, 1, 0, 0, 0x501, 1));
	assert(!rmx_port_awake(0, 0, 1, 0, 0x501, 1));
	for (i = 1; i <= 7; i++)
		assert(!rmx_port_awake(0, 0, 0, i, 0x501, 1));
	for (i = 0; i <= 0x501; i++)
		assert(rmx_port_awake(0, 0, 0, 0, i, 1) == (i == 0x501));
	assert(!rmx_port_awake(0, 0, 0, 0, 0x40000501, 1));
	assert(!rmx_port_awake(0, 0, 0, 0, 0x501, 0));
	assert(!rmx_port_awake(0, 0, 0, 0, 0x501, ~0U));
	assert(!rmx_port_endpoints(0, 0) && !rmx_port_endpoints(0x808, 0x40));
	assert(rmx_port_endpoints(0x808, 0));
	puts("USB cold: reset signature, CHRDET, IPPC and endpoint guards passed");
}

int main(void)
{
	u32 i, j, calls, cases = 0;
	const u32 gates[] = {0x800, 0x1000, 0x2000, 0x10000000, 0x20000000, 0x40000000, 32};

	check_origin();
	check_port();
	init(0, 0, 6, false);
	assert(attempt() && !pm_en && c.clock_writes == 11 && !c.pll_start);
	assert(!rmx_cold_cycle(&c));
	for (i = 0; i < 128; i++) {
		u32 mask = 0;
		for (j = 0; j < 7; j++) if ((i >> j) & 1) mask |= gates[j];
		init(0, mask, 6, false);
		assert(attempt() && !pm_en);
		cases++;
	}
	for (i = 0; i < 8; i++)
		for (j = 0; j < 14; j++) {
			init(i, 0x50003820, (j % 7) + (j / 7) * 128, true);
			assert(attempt() && c.pm_write == i && c.pll_start == 1);
			cases++;
		}
	calls = npm;
	for (i = 1; i <= calls; i++) {
		init(7, C_BRANCH, 0x80, true);
		fail_pm = i;
		assert(!attempt() && c.line && c.pm_bad && low == high);
		if (!last_step) assert(!dispatch_count);
	}
	for (i = 1; i <= 3; i++) {
		init(7, C_BRANCH, 0x80, true);
		reject_en = i;
		assert(!attempt() && !low && !nwrite);
	}
	for (i = 1; i <= 22; i++) {
		init(0, 0, 6, false);
		corrupt = i;
		assert(!attempt() && low && high && mp_count == i && !dispatch_count && !startup_count);
	}
	/* Drop each reset, gate and parent change except the two write-only
	 * update strobes. Status mirrors the selector, not the strobe.
	 */
	for (i = 1; i <= 16; i++) {
		if (i == 6 || i == 9 || i == 11) continue;
		init(0, 0, 6, false);
		drop = i;
		assert(!attempt() && low && high && c.line && !dispatch_count);
	}
	for (i = 1; i <= 3; i++) {
		init(7, C_BRANCH, 0x80, true);
		drop = i;
		assert(!attempt() && !low && !dispatch_count);
	}
	init(1, 0, 6, false); assert(!attempt() && !pm_en && !nwrite);
	for (i = 0; i < 16; i++) {
		if (i == 8) continue;
		init(1, C_BRANCH, 0, true); pm[0x1b4e] = i;
		assert(!attempt() && !pm_en && !nwrite);
	}
	for (i = 0; i < 16; i++) {
		init(7, C_BRANCH, 0, true); pm[0x50] ^= 1U << i;
		assert(!attempt() && !pm_en && !nwrite);
	}
	for (i = 0; i < 32; i++) {
		init(7, C_BRANCH, 0, true); P(0x354) ^= 1U << i;
		assert(!attempt() && !pm_en && !nwrite);
	}
	init(1, C_BRANCH, 0, true); pm[0x204e] ^= 1U << 8; assert(!attempt() && !pm_en);
	init(1, C_BRANCH, 0, true); pm[0x1c40] |= 2; assert(!attempt() && !pm_en);
	puts("Board: 15 VEMC selectors, 16 trap faults, 32 CON1 faults and shared supply drift rejected");
	init(2, C_BRANCH, 0, true); pm[0x2024] = 0; assert(!attempt() && !pm_en);
	init(4, C_BRANCH, 0, true); pm[0x1fc0] = 0; assert(!attempt() && !pm_en);
	init(8, C_BRANCH, 0, true); assert(!attempt() && !pm_en);
	init(0, 0, 6, false); pm[0xa20] = 0; assert(!attempt() && !nwrite);
	init(0, 0, 6, false); pm[8] = 0x5920; assert(!attempt() && !nwrite);
	init(0, 0, 6, false); P(0x354) = 0; assert(!attempt() && !nwrite);
	init(0, 0, 6, false); R(RMX_TDB) = 1; assert(!attempt() && !low && !nwrite);
	init(0, 0, 6, false); fault = RESET_LOW; assert(!attempt() && high && !nwrite);
	init(0, 0, 6, false); fault = RESET_HIGH; assert(!attempt() && high && !dispatch_count);
	init(0, 0, 6, false); fault = OLD_LINK; assert(!attempt() && !mp_count && !dispatch_count);
	init(0, 0, 6, false); fault = DENY_ON; assert(!attempt() && !mp_count && !dispatch_count);
	printf("Cold host: %u clock/rail combinations, %u PMIC failures, 22 PHY corruptions passed\n",
	       cases, calls);
	return 0;
}
