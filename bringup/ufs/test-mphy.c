// SPDX-License-Identifier: GPL-2.0-only
/* No real hardware. Independent offsets, unowned bits and fault model. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t u32;
#include "mt6885-phy.h"

static u32 regs[0xc000 / 4], writes, fail, glitch, stop, reads;
static const u32 order[] = {
	0xa054, 0xa058, 0xa05c, 0xa060, 0xa064, 0xa068, 0xa06c, 0xa050, 0xb000,
	0xa154, 0xa158, 0xa15c, 0xa160, 0xa164, 0xa168, 0xa16c, 0xa150, 0xb100,
	0x8030, 0x8034, 0x8130, 0x8134,
};
static bool vector;

static bool safe(void) { return writes < stop; }
static u32 rd(u32 r)
{
	u32 i;

	assert(safe());
	for (i = 0; i < 22 && r != order[i]; i++)
		;
	assert(i < 22);
	return ++reads == glitch ? ~0U : regs[r / 4];
}

static void wr(u32 r, u32 v)
{
	u32 mask = r == 0xb000 || r == 0xb100 ? 0xf00 :
		   r == 0x8030 || r == 0x8130 ? 0xffff : ~0U;

	assert(safe() && writes < 22 && r == order[writes] && !((regs[r / 4] ^ v) & ~mask));
	if (vector)
		printf(" %04x:%08x", r, v);
	regs[r / 4] = ++writes == fail ? (v ^ (mask & -mask)) : v;
}

static const struct rmx_phy_io bus = { .safe = safe, .read = rd, .write = wr };

static void reset(u32 a, u32 b)
{
	memset(regs, 0x5a, sizeof(regs));
	regs[0x8030 / 4] = (a << 24) | 0x00345678;
	regs[0x8130 / 4] = (b << 24) | 0x00abcdef;
	writes = fail = glitch = reads = 0;
	stop = ~0U;
}

int main(int argc, char **argv)
{
	struct rmx_phy_result p;
	u32 i, j, count;

	vector = argc == 2 && !strcmp(argv[1], "--vectors");
	for (i = 1; i < 255; i++)
		for (j = 1; j < 255; j++) {
			if (vector && j != 255 - i)
				continue;
			reset(i, j);
			p = (struct rmx_phy_result){0};
			if (vector)
				printf("%u %u", i, j);
			assert(rmx_phy_program(&bus, &p) && writes == 22 && p.written == 22);
			assert(p.trim == i + 256 * j && p.final == 0x3fffff && !p.failed);
			assert(!rmx_phy_program(&bus, &p));
			if (vector)
				puts("");
		}
	if (vector)
		return 0;
	count = reads;
	for (i = 0; i < 4; i++) {
		reset(i < 2 ? i * 255 : 17, i >= 2 ? (i - 2) * 255 : 49);
		p = (struct rmx_phy_result){0};
		assert(!rmx_phy_program(&bus, &p) && !writes);
	}
	for (i = 1; i <= 22; i++) {
		reset(0x74, 0x65);
		fail = i;
		p = (struct rmx_phy_result){0};
		assert(!rmx_phy_program(&bus, &p) && p.failed == order[i - 1] && writes == i);
		reset(0x74, 0x65);
		stop = i;
		p = (struct rmx_phy_result){0};
		assert(!rmx_phy_program(&bus, &p) && writes == i);
	}
	for (i = 1; i <= count; i++) {
		reset(0x74, 0x65);
		glitch = i;
		p = (struct rmx_phy_result){0};
		assert(!rmx_phy_program(&bus, &p));
	}
	printf("M-PHY: 64516 lane pairs, 22 write faults, 22 host losses and %u invalid reads passed\n", count);
	return 0;
}
