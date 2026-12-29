// SPDX-License-Identifier: GPL-2.0-only
/* A fault-injecting mock of the SDB registers. All media are synthetic. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#include "sdb-engine.h"
#ifdef NDEBUG
#error Assertions required
#endif

enum fault {
	CLEAN, POWER_OFF, UNSTABLE, STOP_STUCK, BAD_BASE, START_STUCK, TAMPER,
	BUSY, TIMEOUT, FATAL, BAD_OCS, BAD_TAG, UA, UA_ALWAYS, WRONG_SIZE, WRONG_LUN,
	NO_DMA, DIVERGENCE, MEDIA_ERROR, BAD_DIGEST, HINTS, BAD_HINT
};
static struct rmx_reader r;
static _Alignas(4096) u8 mem[4][4096];
static struct {
	u32 regs[0x148/4], checks, irqs, reads, captures, barriers, writes, bells, bases;
	bool published;
	enum fault fault;
} m;
#define REG(k) (m.regs[(k)/4])

static void put32(u8 *p, u32 v)
{
	p[0]=v>>24; p[1]=v>>16; p[2]=v>>8; p[3]=v;
}

static void doorbell(void)
{
	u8 *q=mem[2], *rsp=q+512, *data=mem[3];
	u32 lun=q[2];

	assert(m.published && m.bases==4 && REG(RMX_TRS)==1 && REG(RMX_MRS)==1);
	assert(!REG(RMX_TDB) && !REG(RMX_MDB) && !REG(RMX_IS) && !REG(RMX_IE));
	m.published=false;
	m.bells++;
	assert(mem[0][8]==15 && (mem[0][3]==0x11 || mem[0][3]==0x15));
	if (m.fault==TIMEOUT) {REG(RMX_TDB)=1; return;}
	if (m.fault==FATAL) {REG(RMX_IS)=0x10000; return;}
	REG(RMX_IS)=1;
	mem[0][8]=(m.fault==BAD_OCS ? 1 : 0);
	rsp[3]=(m.fault==BAD_TAG);
	if (!q[0]) {rsp[0]=0x20; return;}
	assert(q[0]==1 && lun<=2);
	rsp[0]=0x21;
	rsp[2]=lun;
	switch (q[16]) {
	case 0:
		if ((m.fault==UA && m.bells==2) || m.fault==UA_ALWAYS) {
			rsp[7]=2; rsp[11]=20; rsp[33]=18;
			rsp[34]=0x70; rsp[36]=6; rsp[41]=10; rsp[46]=0x29;
		}
		break;
	case 0x25:
		put32(data,r.plan.blocks[lun] - (m.fault==WRONG_LUN ? 2 : 1));
		put32(data+4,m.fault==WRONG_SIZE ? 512 : 4096);
		break;
	case 0x28:
		assert(lun==2 && m.reads<RMX_SDB_PAGES && q[24]==1 && !q[23]);
		assert(rmx_sdb_be32(q+18)==r.plan.lba[m.reads]);
		m.reads++;
		if (m.fault==MEDIA_ERROR) {rsp[7]=2; return;}
		if ((m.fault==HINTS || m.fault==BAD_HINT) &&
		    (m.reads==3 || m.reads==11 || m.reads==17 || m.reads==22)) {
			rsp[11]=20; rsp[33]=18; rsp[34]=0x80; rsp[35]=16;
			rsp[36]=1; rsp[38]=1; rsp[41]=(m.fault==BAD_HINT ? 16 : 15);
		}
		if (m.fault!=NO_DMA)
			memset(data,m.reads==4 ? 0 : m.reads,4096);
		if (m.fault==DIVERGENCE) data[4000]^=1;
		break;
	default:
		assert(false);
	}
}
static u32 rd(void *ptr, u32 reg)
{
	assert(ptr==&m && reg<0x148 && !(reg&3));
	if (reg==RMX_CS && m.fault==UNSTABLE && ++m.checks==2)
		return REG(RMX_CS) ^ 0x100;
	return REG(reg);
}
static void wr(void *ptr, u32 reg, u32 val)
{
	assert(ptr==&m);
	m.writes++;
	switch (reg) {
	case RMX_IE: assert(!val); break;
	case RMX_IS: assert(val && val==REG(RMX_IS)); REG(reg)&=~val; return;
	case RMX_TRS: case RMX_MRS:
		assert(val<=1 && !REG(RMX_TDB) && !REG(RMX_MDB));
		if ((!val && m.fault==STOP_STUCK) || (val && m.fault==START_STUCK)) return;
		if (val) assert(m.bases==4);
		break;
	case RMX_TRL: case RMX_TML: case RMX_TRH: case RMX_TMH:
		assert(!REG(RMX_TRS) && !REG(RMX_MRS) && !REG(RMX_TDB) && !REG(RMX_MDB));
		m.bases++;
		if (m.fault==BAD_BASE) val^=1;
		break;
	case RMX_TDB: assert(val==1); doorbell(); return;
	default: assert(false);
	}
	REG(reg)=val;
}
static void pause_us(void *ctx,u32 us) {assert(ctx==&m && us==100);}
static bool power(void *ctx) {assert(ctx==&m); return m.fault!=POWER_OFF;}
static void barrier_io(void *ctx,bool send)
{
	assert(ctx==&m); m.barriers++;
	if (send && r.dma_owned && m.fault==TAMPER) REG(RMX_TRL)^=0x400;
	m.published=send;
}
static bool digest(void *ctx,u32 index,u32 lba,const u8 *data)
{
	assert(ctx==&m && index==m.captures && lba==r.plan.lba[index] && !m.published);
	if (m.fault==BAD_DIGEST) return false;
	for (unsigned j=0;j<4096;j++)
		if (data[j]!=(index==3 ? 0 : index+1)) return false;
	m.captures++;
	return true;
}
static void init(enum fault fault)
{
	memset(&r,0,sizeof r);
	memset(&m,0,sizeof m);
	memset(mem,0,sizeof mem);
	m.fault=fault;
	r.step=RMX_ARMED;
	r.hw=(struct rmx_sdb_hw){&m,rd,wr,pause_us,power,barrier_io,digest};
	r.io=(struct rmx_sdb_io){mem[0],mem[2],mem[3],0x50002000,0x50003000,rmx_next_page,&r,NULL};
	r.tasks=mem[1];
	r.tr_dma=0x50000000; r.tm_dma=0x50001000;
	r.plan=(struct rmx_sdb_plan){{64,128,65536},
		{0,1,2,3,4,5,65528,65529,65530,65531,65535,257,258,259,275,291,307,
		 512,513,514,552,4096}};
	r.boot.cap=REG(RMX_CAP)=0x0107001f;
	r.boot.ver=REG(RMX_VER)=0x200;
	REG(RMX_CS)=0x0f; REG(RMX_CE)=1; REG(RMX_REFCLK)=3;
	REG(RMX_MRS)=REG(RMX_TRS)=1; REG(RMX_IE)=0x400; REG(RMX_IS)=0x101;
	if (fault==BUSY) REG(RMX_TDB)=1;
}
static void complete_to(enum rmx_step end)
{
	for (enum rmx_step i=RMX_SURVEYED;i<=end;i++) {
		assert(rmx_advance(&r,i) && r.step==i);
		assert(!rmx_advance(&r,i));
	}
}
static unsigned failures;
static void must_fail(enum rmx_err why)
{
	for (enum rmx_step i=RMX_SURVEYED;i<=RMX_STOPPED;i++)
		if (rmx_step_allowed(&r,i) && !rmx_advance(&r,i)) break;
	if (r.step!=RMX_FAILED || r.error!=why)
		fprintf(stderr,"case=%u f=%d step=%u actual=%u expected=%u\n",failures,m.fault,r.step,r.error,why);
	assert(r.step==RMX_FAILED && r.error==why);
	u32 saved=m.writes;
	for (unsigned i=1;i<=RMX_STOPPED;i++) assert(!rmx_advance(&r,i));
	assert(saved==m.writes);
	failures++;
}
int main(void)
{
	for (enum rmx_step stop=RMX_OWNED;stop<=RMX_SYSTEM;stop++) {
		init(CLEAN);
		assert(!rmx_advance(&r,RMX_OWNED) && !rmx_advance(&r,RMX_SYSTEM));
		complete_to(stop);
		assert(rmx_advance(&r,RMX_STOPPED) && !REG(RMX_TRS) && !REG(RMX_MRS));
		assert(!r.dma_owned && r.issued==r.answered && r.reads==m.captures);
		assert(r.reads==(stop==RMX_SYSTEM ? 22U : stop==RMX_LP ? 17U : stop==RMX_GPT ? 11U : 0U));
	}
	init(UA); complete_to(RMX_STOPPED);
	assert(r.issued==30 && m.reads==22 && m.captures==22 && !r.dma_owned);
	init(HINTS); complete_to(RMX_STOPPED);
	assert(r.issued==29 && m.bells==29 && m.reads==22 && m.captures==22 && !r.dma_owned);
	assert(r.hpb_pages==((1U<<2)|(1U<<10)|(1U<<16)|(1U<<21)));
	assert(r.hint_header==0x80100100 && r.hint_counts==0x100);
	init(BAD_HINT); must_fail(RMX_REPLY);
	assert(m.captures==2 && r.pages==2 && r.reads==3 && !r.hpb_pages && m.bells==10);
	for (unsigned bit=0;bit<32;bit++) {
		init(CLEAN); REG(RMX_TDB)=1U<<bit; must_fail(RMX_BUSY); assert(!m.writes);
		init(CLEAN); REG(RMX_MDB)=1U<<bit; must_fail(RMX_BUSY); assert(!m.writes);
		if (!(0x711U&(1U<<bit))) {
			init(CLEAN); REG(RMX_IS)=1U<<bit; must_fail(RMX_INTERRUPT); assert(!m.writes);
		}
	}
	for (u32 i=0;i<RMX_SDB_PAGES;i++) {
		init(CLEAN); r.plan.lba[i]=~0U; must_fail(RMX_PLAN); assert(!m.writes);
	}
	init(CLEAN); REG(RMX_AH)=1; must_fail(RMX_AHIT);
	init(CLEAN); REG(RMX_AG)=1U<<31; must_fail(RMX_IRQ);
	init(CLEAN); REG(RMX_CE)=0; must_fail(RMX_HCE);
	init(CLEAN); REG(RMX_VER)=0x300; must_fail(RMX_ID);
	init(CLEAN); REG(RMX_REFCLK)=0; must_fail(RMX_REF);
	init(CLEAN); REG(RMX_CS)=0x1f; must_fail(RMX_HCS);
	init(CLEAN); r.tr_dma=r.tm_dma; must_fail(RMX_MEMORY); assert(!m.writes);
	init(CLEAN); r.io.ucd_dma=UINT64_C(0x100000000); must_fail(RMX_MEMORY); assert(!m.writes);
	init(CLEAN); r.io.data_dma=0x50003001; must_fail(RMX_MEMORY);
	init(CLEAN); complete_to(RMX_SURVEYED); REG(RMX_IE)=0; must_fail(RMX_UNSTABLE);
	init(CLEAN); complete_to(RMX_OWNED); REG(RMX_TDB)=1; must_fail(RMX_BUSY); assert(!m.bells);
	const enum rmx_err errors[]={RMX_SUCCESS,RMX_POWER,RMX_UNSTABLE,RMX_STOP,RMX_BASE,RMX_START,
		RMX_ABORT,RMX_BUSY,RMX_TIMEOUT,RMX_ABORT,RMX_REPLY,RMX_REPLY,RMX_SUCCESS,RMX_SCSI,
		RMX_REPLY,RMX_CAPACITY,RMX_DIGEST,RMX_DIGEST,RMX_SCSI,RMX_DIGEST};
	for (int f=POWER_OFF;f<=BAD_DIGEST;f++) {
		if (f==UA) continue;
		init(f); must_fail(errors[f]);
		if (f<=BUSY) assert(!m.bells);
		if (f<NO_DMA) assert(!m.reads);
		if (f>=NO_DMA) assert(m.reads==1 && !m.captures);
		if (f==TIMEOUT) assert(r.issued==1 && !r.answered && REG(RMX_TDB)==1);
		if (f==STOP_STUCK) assert(!m.bases);
	}
	printf("One-shot SDB engine: staged stops, full synthetic read and %u terminal faults passed\n",failures);
	return 0;
}
