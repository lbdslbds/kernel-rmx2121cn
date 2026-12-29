// SPDX-License-Identifier: GPL-2.0-only
/* Includes the same state transitions and address filter as the real build. */
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#include "ro-policy.h"
#include "ro-handoff.h"

static u32 regs[0x148 / 4], stores, fault_at, fault_reg;
static bool power;
static struct rmx_handoff test;
#define REG(r) regs[(r)/4]
static u32 get(u32 r) { assert(r < 0x148 && !(r & 3)); return REG(r); }
static void put(u32 r, u32 val)
{
	assert(!REG(RMX_TDB) && !REG(RMX_MDB) && power);
	switch (r) {
	case RMX_TRL: case RMX_TML: case RMX_TRH: case RMX_TMH:
		assert(!REG(RMX_TRS) && !REG(RMX_MRS) && !REG(RMX_IE) && !REG(RMX_IS));
		assert(val == (r == RMX_TRL ? test.tr : r == RMX_TML ? test.tm : 0));
		break;
	case RMX_TRS: case RMX_MRS:
		assert(val < 2 && !REG(RMX_IE) && !REG(RMX_IS));
		if (val) assert(rmx_owned(&test));
		break;
	case RMX_IE:
		assert(!val);
		break;
	case RMX_IS:
		assert(val == test.pending && !(val & ~0x711U));
		val = REG(RMX_IS) & ~val;
		break;
	default: assert(false);
	}
	REG(r) = val;
	if (++stores == fault_at)
		REG(fault_reg) ^= 1;
}
static bool powered(void) { return power; }
static void pause_mock(void) {}
static void reset(void)
{
	memset(regs, 0, sizeof(regs));
	stores = fault_at = 0;
	power = true;
	test = (struct rmx_handoff){
		.rd = get, .wr = put, .power = powered, .settle = pause_mock,
		.cap = 0x2107001f, .tr = 0x82000000, .tm = 0x82001000,
	};
	REG(RMX_CAP) = test.cap;
	REG(RMX_VER) = 0x200;
	REG(RMX_CE) = REG(RMX_TRS) = REG(RMX_MRS) = 1;
	REG(RMX_CS) = 15;
	REG(RMX_REF) = 3;
	REG(RMX_IE) = 0x10001;
	REG(RMX_IS) = 0x110;
}

static void queues(void)
{
	const u32 faults[] = {RMX_CAP, RMX_VER, RMX_AH, RMX_IE, RMX_IS, RMX_CS, RMX_CE,
		RMX_AG, RMX_TDB, RMX_TRS, RMX_MDB, RMX_MRS, RMX_REF};
	u32 n = 0;
	reset();
	assert(rmx_survey(&test) && !stores && rmx_start_queues(&test));
	assert(stores == 10 && rmx_owned(&test) && rmx_halt(&test));
	assert(stores == 12 && !REG(RMX_MRS) && !REG(RMX_TRS));
	for (u32 i = 0; i < sizeof(faults) / sizeof(faults[0]); i++) {
		for (u32 j = 0; j <= 10; j++) {
			reset();
			assert(rmx_survey(&test));
			fault_at = j;
			fault_reg = faults[i];
			if (!j) REG(fault_reg) ^= 1;
			assert(!rmx_start_queues(&test) && stores == j);
			n++;
		}
	}
	reset();
	assert(rmx_survey(&test));
	test.tr = test.tm;
	assert(!rmx_start_queues(&test) && !stores);
	reset();
	power = false;
	assert(!rmx_survey(&test) && !stores);
	reset();
	REG(RMX_IS) = 0x8000;
	assert(!rmx_survey(&test) && !stores);
	reset();
	assert(rmx_survey(&test) && rmx_start_queues(&test));
	REG(RMX_TDB) = 1;
	assert(!rmx_halt(&test) && stores == 10);
	printf("Inherited queue tests: %u injected faults, no unsafe store\n", n);
}

static void policy(void)
{
	struct rmx_ro_range r = {4608, 256, 4096, 256, 1280};
	u8 c[16] = {0};
	assert(rmx_range_valid(&r));
	assert(rmx_bus_span(0xfffff000, 4096) && !rmx_bus_span(0xfffff000, 4097));
	assert(!rmx_bus_span(0xfffff000, 8192) && !rmx_bus_span(0xfffffffffffffffcULL, 8));
	assert(!rmx_bus_span(0x3ffffffc, 16) && !rmx_bus_span(0x40000000, 0));
	for (u32 op = 0; op <= 255; op++)
		for (u32 arg = 0; arg <= 255; arg++) {
			c[0] = op;
			c[1] = arg;
			c[8] = 1;
			for (u32 len = 6; len <= 16; len++) {
				assert(!rmx_classify(&r, 5, 2, c, len, 2, 4096));
				assert(!rmx_classify(&r, 5, 1, c, len, 1, 4096));
				assert(!rmx_classify(&r, 5, 0x81, c, len, 1, 4096));
				assert(!rmx_classify(&r, 9, 2, c, len, 1, 4096));
				if (op != 0x03 && op != 0x12 && op != 0x5a && op != 0x28)
					assert(!rmx_classify(&r, 5, 2, c, len, 1, 4096));
				if (op != 0)
					assert(!rmx_classify(&r, 5, 2, c, len, 0, 0));
				assert((rmx_classify(&r, 5, 2, c, len, 1, 32) != 0) ==
				       ((len == 6 && (op == 3 || op == 0x12)) ||
					(len == 10 && op == 0x5a) || (len == 16 && op == 0x9e && arg == 0x10)));
			}
		}
	for (u32 stage = 2; stage <= 6; stage++)
		for (u32 lba = 0; lba <= r.blocks; lba++)
			for (u32 k = 1; k <= 33; k++) {
				u32 end = lba + k;
				bool gpt = end <= 6 || (lba >= 4600 && end <= 4608);
				bool lp = k == 1 && (lba == 257 || lba == 258 || lba == 259 ||
						     lba == 275 || lba == 291 || lba == 307);
				bool system = lba >= 512 && end <= 1792;
				enum rmx_ro_kind want = stage < 3 || stage > 5 || k > 32 ? RO_DENY :
					gpt ? RO_GPT : stage >= 4 && lp ? RO_LP :
					stage == 5 && system ? RO_SYSTEM : RO_DENY;
				u8 read10[10] = {0x28, 0, 0, 0, lba >> 8, lba, 0, 0, k, 0};
				u8 read16[16] = {0x88, 0, 0, 0, 0, 0, 0, 0, lba >> 8, lba, 0, 0, 0, k};
				assert(rmx_classify(&r, stage, 2, read10, 10, 1, k * 4096) == want);
				assert(rmx_classify(&r, stage, 2, read16, 16, 1, k * 4096) == want);
				assert(!rmx_classify(&r, stage, 2, read10, 10, 1, k * 4096 - 1));
				read16[2] = 1;
				assert(!rmx_classify(&r, stage, 2, read16, 16, 1, k * 4096));
			}
	r.span = ~0U;
	assert(!rmx_range_valid(&r));
	r.span = 4096;
	r.offset = ~0U;
	assert(!rmx_range_valid(&r));
	puts("65536 opcode/argument pairs and 760485 stage/LBA/length cases passed");
}

int main(void)
{
	queues();
	policy();
	return 0;
}
