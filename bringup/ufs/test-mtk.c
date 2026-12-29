// SPDX-License-Identifier: GPL-2.0-only
/* No device, MMIO or firmware. Model the link, PM handshakes and doorbells. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#include "ro-policy.h"
#include "ro-handoff.h"
#include "mtk-link.h"
#include "mtk-mgmt.h"

static u32 regs[0x2300 / 4], mib[65536], dispatch_count, fail_at, change_at;
static u32 level, hci_pulses, fault, startup_count, notify_on, notify_off, writes;
static bool low, high, powered;
static struct rmx_handoff io;
static struct rmx_link link_state;
#define R(r) regs[(r) / 4]

enum {
	RESET_LOW = 1, RESET_HIGH, HCI_STUCK, CE_STUCK, CE_DISABLE, OLD_LINK,
	EMPTY_LINK, LOST_LINK, ERROR_IRQ, GATE_STALE, OPEN_STALE, BAD_RATE,
	BAD_STATE, POWER_STATUS, DENY_OFF, DENY_ON, MISSING_COMPLETION,
	DENY_LANES, DENY_GEAR, UNSTABLE_XO, INJECT_LINE, FATAL_LINE, OPTIONAL_LPM,
	H8_ACTIVE, H8_CHANGED, H8_NO_WAKE, H8_PARTIAL, H8_WRONG_OP, H8_NO_CLOCK
};

static bool power(void) { return powered; }
static void settle(void) {}
static void delay(u32 us) { assert(us && us <= 15000); }
static u32 rd(u32 reg)
{
	assert(!(reg & 3) && reg < sizeof(regs));
	if (reg == MTK_PROBE) {
		assert(R(MTK_SEL) == 0x20);
		return (fault == BAD_STATE && level == 3 ? 2 : level) << 28;
	}
	if (reg == MTK_PA_ERROR)
		assert(startup_count == 1);
	return R(reg);
}
static void wr(u32 reg, u32 val)
{
	assert(powered && !R(RMX_MDB) && !R(RMX_TDB));
	writes++;
	switch (reg) {
	case RMX_CE:
		assert(!val && !R(RMX_TRS) && !R(RMX_MRS) && !R(RMX_IE));
		if (fault == CE_DISABLE) return;
		R(RMX_CS) = level = 0;
		break;
	case RMX_TRL: case RMX_TML: case RMX_TRH: case RMX_TMH:
		assert(startup_count == 1 && !R(RMX_TRS) && !R(RMX_MRS));
		assert(val == (reg == RMX_TRL ? io.tr : reg == RMX_TML ? io.tm : 0));
		break;
	case RMX_TRS: case RMX_MRS:
		assert(val <= 1 && !R(RMX_IE) && !R(RMX_IS));
		if (val) assert(startup_count && rmx_owned(&io));
		break;
	case RMX_IE:
		assert(!val);
		break;
	case RMX_IS:
		assert(val == R(RMX_IS) && !(val & ~0x775U));
		val = 0;
		break;
	case MTK_SEL:
		assert(val == 0x20 || !val);
		break;
	case RMX_REF:
		assert((!val && level == 3) || (val == 1 && notify_on));
		if ((!val && fault == GATE_STALE) || (val && fault == OPEN_STALE))
			return;
		val = val ? 3 : 0;
		break;
	default:
		assert(false);
	}
	R(reg) = val;
}

static int pin(bool release)
{
	assert(!R(RMX_CE) && !R(RMX_IE) && !R(RMX_TRS) && !R(RMX_MRS));
	if (release) {
		assert(low && !high);
		high = true;
		return fault == RESET_HIGH ? -2 : 0;
	}
	assert(!low);
	low = true;
	return fault == RESET_LOW ? -1 : 0;
}

static void pulse(void)
{
	assert(low && high && !R(RMX_CE) && !hci_pulses++);
	if (fault == HCI_STUCK)
		R(RMX_TRS) = 1;
}
static int notify(bool on)
{
	if (on) {
		notify_on++;
		return fault == DENY_ON ? -4 : 0;
	}
	assert(level == 3 && !R(RMX_REF));
	notify_off++;
	return fault == DENY_OFF ? -4 : 0;
}
static void start(void)
{
	assert(!R(RMX_CE) && !R(RMX_TRS) && !R(RMX_IE) && R(RMX_REF) == 3 && hci_pulses);
	R(RMX_CE) = fault != CE_STUCK;
	R(RMX_CS) = fault == OLD_LINK ? 15 : 14;
	level = 1;
}
static void dispatch(u32 op, u32 id, u32 arg)
{
	assert(powered && R(RMX_CE) && !R(RMX_IE) && !R(RMX_IS) && R(RMX_REF) == 3);
	assert(!R(RMX_MDB) && !R(RMX_TDB) && id < 65536 && low && high);
	dispatch_count++;
	R(MTK_UIC_A2) = 0;
	R(RMX_IS) = 0x400;
	if (dispatch_count == fail_at) {
		R(MTK_UIC_A2) = 1;
		return;
	}
	if (dispatch_count == change_at) {
		R(RMX_IS) |= 0x800;
		return;
	}
	switch (op) {
	case 1:
		R(MTK_UIC_A3) = mib[id];
		break;
	case 2:
		assert(id == MTK_CTRL || id == MTK_SAVE || id == MTK_SCRAMBLE ||
		       id == MTK_LCC || id == MTK_DEBUG || id == MTK_TXGEAR || id == MTK_RXGEAR ||
		       id == MTK_TXLANES || id == MTK_RXLANES || id == MTK_RXTERM || id == MTK_TXTERM ||
		       id == MTK_SERIES || id == MTK_PA_PWR ||
		       (id >= 0x15b0 && id <= 0x15b5) || (id >= 0xd041 && id <= 0xd043));
		mib[id] = arg;
		if (id == MTK_PA_PWR) {
			assert(arg == 0x11 && mib[MTK_TXTERM] && mib[MTK_RXTERM]);
			R(RMX_IS) |= 0x10;
			R(RMX_CS) = fault == POWER_STATUS ? 15 : 0x10f;
			if (fault == BAD_RATE) mib[MTK_SERIES] = 1;
		}
		break;
	case 3:
		assert(id == MTK_MAXRX);
		R(MTK_UIC_A3) = fault == DENY_GEAR ? 0 : 4;
		break;
	case 0x16:
		assert(!id && !arg && !startup_count++ && !(R(RMX_CS) & 1));
		level = 2;
		R(RMX_CS) = fault == EMPTY_LINK ? 14 : 15;
		R(RMX_IS) |= 0x100;
		if (fault == ERROR_IRQ) R(RMX_IS) |= 0x800;
		if (fault == INJECT_LINE || fault == FATAL_LINE) {
			R(RMX_IS) |= 4;
			R(MTK_PA_ERROR) = fault == INJECT_LINE ? 0x80000010U : 0x80000001U;
		}
		mib[MTK_RXCONN] = mib[MTK_TXCONN] = fault == DENY_LANES ? 1 : 2;
		mib[MTK_RXLANES] = mib[MTK_TXLANES] = mib[MTK_RXGEAR] = mib[MTK_TXGEAR] = 1;
		mib[MTK_PA_PWR] = 0x55;
		mib[MTK_MAXRX] = 3;
		break;
	case 0x17:
		assert(level == 2 && !id && !arg);
		R(RMX_IS) |= 0x40;
		R(RMX_CS) = fault == H8_ACTIVE ? 0x10f : 0x108;
		level = 3;
		break;
	case 0x18:
		assert(level == 3 && R(RMX_CS) == 0x108 && !id && !arg);
		R(RMX_IS) |= 0x20;
		R(RMX_CS) = fault == H8_NO_WAKE ? 0x108 : fault == H8_PARTIAL ? 0x109 : 0x10f;
		level = fault == LOST_LINK ? 4 : 2;
		break;
	default:
		assert(false);
	}
	if (fault == MISSING_COMPLETION)
		R(RMX_IS) = 0;
}

static const struct rmx_mtk_ops ops = {
	.delay = delay, .reset_pin = pin, .hci_pulse = pulse,
	.notify = notify, .hce_start = start, .dispatch = dispatch,
};

static void reset(u32 how, u32 f)
{
	memset(regs, 0, sizeof(regs));
	memset(mib, 0, sizeof(mib));
	low = high = false;
	powered = true;
	fault = f;
	hci_pulses = startup_count = notify_on = notify_off = writes = 0;
	fail_at = change_at = dispatch_count = 0;
	io = (struct rmx_handoff){.rd = rd, .wr = wr, .power = power, .settle = settle,
		.cap = 0x2107001f, .tr = 0x81000000, .tm = 0x81001000};
	link_state = (struct rmx_link){.io = &io, .ops = &ops};
	R(RMX_CAP) = io.cap;
	R(RMX_VER) = 0x200;
	R(RMX_REF) = how == 3 ? 0 : 3;
	R(RMX_CE) = how < 2;
	R(RMX_CS) = how == 0 ? 0x10f : how == 1 ? 14 : 0;
	R(RMX_TRS) = R(RMX_MRS) = !how;
	R(RMX_IE) = how == 0 ? 0x101 : 0;
	R(RMX_IS) = how == 0 ? 0x110 : 0;
	level = how == 0 ? 2 : 0;
	mib[MTK_CTRL] = f == OPTIONAL_LPM;
	mib[MTK_SAVE] = 64;
	mib[MTK_DEBUG] = 32;
}

static void command(u32 k, u8 *req)
{
	memset(req, 0, 32);
	req[3] = 31;
	if (!k) return;
	req[0] = 0x16;
	req[5] = k == 1 ? 0x81 : 1;
	req[12] = k == 1 ? 6 : k == 2 ? 5 : 1;
	req[13] = k <= 2 ? 1 : k == 3 ? 0 : 2;
	req[14] = k == 4 ? 2 : 0;
	req[19] = k >= 3 ? 255 : 0;
}

static bool handshake(struct rmx_init_seq *m, bool inject)
{
	const u32 plan[] = {0, 1, 2, 2, 3, 4};
	u8 p[512], q[32];

	for (u32 i = 0; i < 6; i++) {
		u32 k = plan[i];
		for (u32 trial = 0; trial < 5; trial++) {
			command(trial, q);
			assert(rmx_mtk_permit(m, q) == (trial == k));
		}
		command(k, q);
		if (!rmx_mtk_permit(m, q)) return false;
		if (inject) {
			for (u32 j = 0; j < 32; j++) {
				for (u32 t = 1; t <= 255; t++) {
					q[j] ^= t;
					assert(!rmx_mtk_permit(m, q));
					q[j] ^= t;
				}
			}
		}
		m->sent++;
		assert(!rmx_mtk_permit(m, q));
		memset(p, 0, sizeof(p));
		memcpy(p, q, 32);
		p[0] = k ? 0x36 : 0x20;
		p[23] = i == 2;
		if (k == 3) {
			p[11] = p[19] = p[32] = 64;
			p[38] = 3;
			p[48] = 3;
		}
		if (k == 4) {
			p[11] = p[19] = p[32] = 35;
			p[33] = p[34] = 2;
			p[35] = 1;
			p[42] = 12;
			p[49] = 32;
		}
		if (inject) {
			for (u32 j = 0; j < 32; j++) {
				for (u32 bit = 0; bit < 8; bit++) {
					struct rmx_init_seq invalid = *m;
					p[j] ^= 1U << bit;
					if (!(j == 23 && bit == 0 && (k == 1 || k == 2)))
						assert(!rmx_mtk_response(&invalid, p, 8192));
					p[j] ^= 1U << bit;
				}
			}
			struct rmx_init_seq invalid = *m;
			invalid.ocs = 1;
			assert(!rmx_mtk_response(&invalid, p, 8192));
			if (k == 4) {
				invalid = *m;
				assert(!rmx_mtk_response(&invalid, p, 8193));
			}
		}
		if (!rmx_mtk_response(m, p, 8192)) return false;
	}
	for (u32 k = 0; k < 5; k++) {
		command(k, q);
		assert(!rmx_mtk_permit(m, q));
	}
	return rmx_mtk_complete(m) && m->polls == 2;
}

static bool run(void)
{
	struct rmx_link *s = &link_state;
	struct rmx_init_seq m = {0};

	if (!rmx_mtk_inspect(s) || !rmx_mtk_reset(s) || !rmx_mtk_startup(s) || !rmx_mtk_lists(s))
		return false;
	if (!handshake(&m, false)) return false;
	s->phase = 16;
	if (!rmx_mtk_fast(s)) return false;
	for (u32 i = 0; i < 4; i++) {
		if (!rmx_mtk_sleep(s)) return false;
		assert(!R(RMX_REF) && level == 3 && R(RMX_CS) == 0x108 && s->h8_cs == 0x108);
		if (fault == UNSTABLE_XO) R(RMX_REF) = 3;
		if (fault == H8_CHANGED) R(RMX_CS) = 0x10f;
		if (fault == H8_NO_CLOCK) s->clk_off = 0;
		if (fault == H8_WRONG_OP) {
			R(RMX_REF) = 3;
			s->clk_on++;
			s->phase = 25;
			return rmx_mtk_set(s, MTK_SAVE, 13);
		}
		if (!rmx_mtk_wake(s)) return false;
		assert(R(RMX_REF) == 3 && level == 2 && s->cycles == i + 1 &&
		       R(RMX_CS) == 0x10f && s->awake_cs == 0x10f);
	}
	return s->gated == 15 && s->restored == 15 && s->uic == s->uic_ok && s->gear == 3 &&
	       s->pin && s->disabled && s->pulse && s->start && s->mode == 17 && s->phase == 20;
}

int main(void)
{
	const u32 bad[] = {RMX_IE, RMX_CE, RMX_VER, RMX_TRS, RMX_MRS, RMX_IS, RMX_AG,
			    RMX_TDB, RMX_MDB, RMX_REF, RMX_AH, RMX_CS, RMX_CAP};
	struct rmx_init_seq m = {0};
	u32 commands;
	assert(handshake(&m, true));
	printf("Restricted initialization: 48960 request changes, 1533 response bit faults rejected\n");
	for (u32 i = 0; i < 4; i++) {
		reset(i, 0);
		assert(run() && startup_count == 1 && notify_off == 4 && notify_on == 4 + (i == 3));
		assert(!rmx_mtk_sleep(&link_state));
		assert(!rmx_mtk_reset(&link_state) && hci_pulses == 1);
	}
	reset(0, INJECT_LINE);
	assert(run());
	reset(0, OPTIONAL_LPM);
	assert(run());
	for (u32 i = H8_ACTIVE; i <= H8_NO_CLOCK; i++) {
		reset(0, i);
		assert(!run() && link_state.line && !link_state.ready && !link_state.cycles);
		if (i == H8_ACTIVE) assert(!notify_off);
		if (i == H8_CHANGED || i == H8_WRONG_OP || i == H8_NO_CLOCK)
			assert(link_state.op == 0x17 && dispatch_count == 46);
		if (i == H8_NO_WAKE || i == H8_PARTIAL)
			assert(link_state.op == 0x18 && dispatch_count == 47);
	}
	printf("Hibern8: 6 invalid state and wake sequences rejected\n");
	reset(0, 0);
	assert(run());
	commands = dispatch_count;
	for (u32 i = 1; i <= commands; i++) {
		reset(0, 0);
		fail_at = i;
		assert(!run() && link_state.line && !link_state.ready && dispatch_count == i);
		reset(0, 0);
		change_at = i;
		assert(!run() && link_state.line && !link_state.ready && dispatch_count == i);
	}
	for (u32 i = 1; i <= FATAL_LINE; i++) {
		if (i == INJECT_LINE) continue;
		reset(0, i);
		assert(!run() && link_state.line && !link_state.ready && low == high);
		if (i == RESET_LOW || i == RESET_HIGH) assert(!hci_pulses && high);
		if (i == CE_DISABLE) assert(!low);
		if (i == OLD_LINK) assert(!startup_count);
	}
	for (u32 i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
		reset(0, 0);
		assert(rmx_mtk_inspect(&link_state) && !writes);
		R(bad[i]) ^= 1;
		assert(!rmx_mtk_reset(&link_state) && !writes && !low);
	}
	reset(0, 0);
	assert(rmx_mtk_inspect(&link_state));
	powered = false;
	assert(!rmx_mtk_reset(&link_state) && !writes && !low);
	printf("MT6885 synthetic: 4 boot states, 4 Hibern8 cycles, %u UIC fault injections passed\n",
	       2 * commands);
	return 0;
}
