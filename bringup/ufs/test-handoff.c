// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
typedef uint32_t u32;
typedef uint16_t u16;
#define __init
#include "handoff-policy.h"

struct fixture {
	u32 clocks[2][3];
	u16 rails[8];
	unsigned int reads, samples, fail_at;
};

static bool clocks(void *ctx, u32 *a, u32 *b, u32 *c)
{
	struct fixture *f = ctx;
	assert(f->samples < 2);
	const u32 *p = f->clocks[f->samples++];
	*a = p[0]; *b = p[1]; *c = p[2];
	return f->fail_at != 10;
}

static bool monitor(void *ctx, unsigned int i, u16 *out)
{
	struct fixture *f = ctx;
	assert(f->reads < 8 && f->reads % 4 == i);
	*out = f->rails[f->reads++];
	return f->fail_at != f->reads;
}

static struct rmx_ufs_sample check(struct fixture *f, bool tree, bool usb, u16 chip, u32 state)
{
	const struct rmx_ufs_io io = {f, clocks, monitor};
	f->samples = f->reads = 0;
	struct rmx_ufs_sample s = rmx_ufs_collect(tree, usb, chip, &io);
	assert(s.state == state);
	if (state != RMX_UFS_SAMPLED)
		assert(!(s.gated || s.rails || s.mux));
	if (state < RMX_UFS_CLOCK_ERROR)
		assert(!f->reads && !f->samples);
	return s;
}

int main(void)
{
	struct fixture f = {0};
	check(&f, false, true, 0x5930, RMX_UFS_TREE_MISMATCH);
	check(&f, true, false, 0x5930, RMX_UFS_PREREQ_MISSING);
	check(&f, true, true, 0x5920, RMX_UFS_PREREQ_MISSING);
	for (unsigned int i = 1; i <= 8; i++) {
		f.fail_at = i;
		check(&f, true, true, 0x5930, RMX_UFS_MONITOR_ERROR);
		assert(f.reads == i);
	}
	f.fail_at = 10;
	check(&f, true, true, 0x5930, RMX_UFS_CLOCK_ERROR);
	assert(!f.reads);
	f.fail_at = 0;
	f.rails[7] = 0xffff;
	check(&f, true, true, 0x5930, RMX_UFS_MONITOR_ERROR);
	f.rails[7] = 1;
	check(&f, true, true, 0x5930, RMX_UFS_UNSTABLE);
	f.rails[3] = f.rails[0] = f.rails[4] = 1;
	for (unsigned int i = 0; i < 3; i++) {
		f.clocks[1][i] = ~0U;
		check(&f, true, true, 0x5930, RMX_UFS_CLOCK_ERROR);
		f.clocks[1][i] = 0;
	}
	f.clocks[1][2] = 7U << 16;
	check(&f, true, true, 0x5930, RMX_UFS_CLOCK_ERROR);
	f.clocks[1][2] = 0;
	for (unsigned int word = 0; word < 3; word++) {
		const u32 masks[] = {0x70003800, 0x20, 0x870000};
		for (unsigned int bit = 0; bit < 32; bit++) {
			f.clocks[1][word] = 1U << bit;
			bool watched = (masks[word] & (1U << bit)) != 0;
			check(&f, true, true, 0x5930, watched ? RMX_UFS_UNSTABLE : RMX_UFS_SAMPLED);
		}
		f.clocks[1][word] = 0;
	}
	f.clocks[0][0] = f.clocks[1][0] = 0x10000801;
	f.clocks[0][1] = f.clocks[1][1] = 0x20;
	f.clocks[0][2] = f.clocks[1][2] = 0x8500ff;
	struct rmx_ufs_sample s = check(&f, true, true, 0x5930, RMX_UFS_SAMPLED);
	assert(s.gated == 0x10000820 && s.mux == 0x85 && s.rails == 9);
	assert(f.samples == 2 && f.reads == 8);
	puts("UFS handoff checks passed with synthetic clocks and power monitors");
	return 0;
}
