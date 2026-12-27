// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t u32;
typedef uint16_t u16;
#define __init
#include "handoff-policy.h"
#include "host-policy.h"

struct mock {
	u32 supply[3], regs[18];
	unsigned int n, maps, reads, unmaps, fail;
};

static bool power(void *ctx, u32 *flags)
{
	struct mock *m = ctx;
	assert(m->n < 3 && !m->unmaps);
	*flags = m->supply[m->n++];
	return m->n != m->fail;
}
static bool map(void *ctx)
{
	struct mock *m = ctx;
	assert(!m->maps && m->n == 2);
	m->maps++;
	return m->fail != 4;
}
static u32 readreg(void *ctx, u32 off)
{
	struct mock *m = ctx;
	const u32 legal[] = {0,8,0x30,0x34,0x144,0x58,0x78,0x60,0x80};
	assert(m->maps == 1 && !m->unmaps && m->reads < 18);
	assert(off == legal[m->reads % 9]);
	return m->regs[m->reads++];
}
static void unmap(void *ctx)
{
	struct mock *m = ctx;
	assert(m->maps == 1 && !m->unmaps && m->fail != 4);
	m->unmaps++;
}
static void check(struct mock *m, struct rmx_ufs_sample boot, u32 expected)
{
	const struct rmx_hci_io io = {m,power,map,readreg,unmap};
	m->n = m->maps = m->reads = m->unmaps = 0;
	struct rmx_hci_sample v = rmx_hci_collect(&boot,&io);
	assert(v.state == expected);
	if (v.state == RMX_HCI_PREREQ)
		assert(!m->n);
	if (v.state < RMX_HCI_MAP_FAILED)
		assert(!m->maps && !m->reads);
	else
		assert(m->maps==1);
	if (v.state == RMX_HCI_POST_POWER_ERROR || v.state == RMX_HCI_POST_POWER_CHANGED)
		assert(m->n == 3 && m->reads == 18 && v.supply == 0);
	assert(m->unmaps == (m->maps && m->fail != 4));
	if (v.state == RMX_HCI_SAMPLED) {
		assert(v.supply == 7 && m->n == 3 && m->reads == 18);
		assert(!memcmp(v.values,m->regs,sizeof(v.values)));
	} else {
		for (unsigned int i = 0; i < RMX_HCI_N; i++)
			assert(!v.values[i]);
	}
}
int main(void)
{
	const struct rmx_ufs_sample good = {RMX_UFS_SAMPLED,0,6,15};
	struct mock m = {.supply={7,7,7}};
	const u32 fake[] = {0x810007,0x200,9,1,3,0,0,1,0};
	memcpy(m.regs,fake,sizeof(fake));
	memcpy(m.regs+9,fake,sizeof(fake));
	(void)rmx_ufs_collect;
	check(&m,good,RMX_HCI_SAMPLED);
	for (unsigned int i=0; i<32; i++) {
		struct rmx_ufs_sample b=good;
		b.gated = 1U << i;
		check(&m,b,RMX_HCI_PREREQ);
		b=good; b.rails ^= 1U << i;
		check(&m,b,RMX_HCI_PREREQ);
		b=good; b.mux ^= 1U << i;
		check(&m,b,RMX_HCI_PREREQ);
		b=good; b.state ^= 1U << i;
		check(&m,b,RMX_HCI_PREREQ);
	}
	for (unsigned int i=0; i<=16; i++) {
		m.supply[0]=m.supply[1]=i;
		check(&m,good,i==7 ? RMX_HCI_SAMPLED : i==16 ? RMX_HCI_POWER_ERROR : RMX_HCI_POWER_OFF);
	}
	m.supply[0]=7; m.supply[1]=5;
	check(&m,good,RMX_HCI_POWER_CHANGED);
	m.supply[1]=7; m.supply[2]=5;
	check(&m,good,RMX_HCI_POST_POWER_CHANGED);
	m.supply[2]=16;
	check(&m,good,RMX_HCI_POST_POWER_ERROR);
	m.supply[2]=7;
	for (m.fail=1; m.fail<=4; m.fail++)
		check(&m,good,m.fail==4 ? RMX_HCI_MAP_FAILED :
		      m.fail==3 ? RMX_HCI_POST_POWER_ERROR : RMX_HCI_POWER_ERROR);
	m.fail=0;
	for (unsigned int i=0; i<18; i++) {
		u32 previous=m.regs[i];
		m.regs[i]=~0U;
		check(&m,good,RMX_HCI_INVALID);
		assert(m.reads==i+1);
		m.regs[i]=previous ^ 0x80;
		check(&m,good,RMX_HCI_CHANGED);
		m.regs[i]=previous;
	}
	for (unsigned int i=0; i<2; i++) {
		m.regs[i]=0;
		check(&m,good,RMX_HCI_INVALID);
		m.regs[i]=fake[i];
	}
	puts("HCI observation policy passed, synthetic I/O only");
}
