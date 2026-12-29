/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_SDB_ENGINE_H
#define RMX_SDB_ENGINE_H
/* One-shot diagnostic. Only sdb-driver.h provides real I/O. No UIC, HCE,
 * task commands, clear-list writes, PHY, regulator or device-reset operations.
 * No data or addresses accepted over the command channel.
 */
#include "sdb-command.h"
#if RMX_SDB_ALLOW_SET_INIT
#error Firmware handoff never issues SET_FLAG
#endif

#define RMX_SDB_PAGES 22
#define RMX_SDB_GPT_END 11
#define RMX_SDB_LP_END 17
#define RMX_SDB_PLAN_BYTES (8 + 16 + 12 + RMX_SDB_PAGES * 4 + 4)

enum rmx_step {
	RMX_OFF, RMX_ARMED, RMX_SURVEYED, RMX_OWNED, RMX_RESPONDING,
	RMX_IDENTIFIED, RMX_GPT, RMX_LP, RMX_SYSTEM, RMX_STOPPED, RMX_FAILED
};

enum rmx_err {
	RMX_SUCCESS, RMX_BOOT, RMX_PLAN, RMX_PLATFORM, RMX_MEMORY, RMX_POWER,
	RMX_UNSTABLE, RMX_ID, RMX_HCE, RMX_REF, RMX_HCS, RMX_AHIT, RMX_BUSY,
	RMX_RUN, RMX_IRQ, RMX_INTERRUPT, RMX_STOP, RMX_BASE, RMX_START, RMX_DESC,
	RMX_ABORT, RMX_TIMEOUT, RMX_REPLY, RMX_SCSI, RMX_CAPACITY, RMX_DIGEST
};

enum rmx_reg {
	RMX_CAP = 0x00, RMX_VER = 0x08, RMX_AH = 0x18, RMX_IS = 0x20, RMX_IE = 0x24,
	RMX_CS = 0x30, RMX_CE = 0x34, RMX_AG = 0x4c, RMX_TRL = 0x50, RMX_TRH = 0x54, RMX_TDB = 0x58,
	RMX_TRS = 0x60, RMX_TML = 0x70, RMX_TMH = 0x74, RMX_MDB = 0x78, RMX_MRS = 0x80,
	RMX_REFCLK = 0x144
};

struct rmx_sdb_snapshot {
	u32 cap, ver, hcs, hce, ref, ahit, ie, is, tr, tm, tr_run, tm_run, ag;
};

struct rmx_sdb_plan {
	u32 blocks[3], lba[RMX_SDB_PAGES];
};

struct rmx_sdb_hw {
	void *ctx;
	u32 (*rd)(void *, u32);
	void (*wr)(void *, u32, u32);
	void (*pause_us)(void *, u32);
	bool (*powered)(void *);
	void (*barrier_io)(void *, bool);
	bool (*digest)(void *, u32, u32, const u8 *);
};

struct rmx_reader {
	struct rmx_sdb_hw hw;
	struct rmx_sdb_io io;
	struct rmx_sdb_plan plan;
	struct rmx_sdb_snapshot boot, entry, last;
	struct rmx_sdb_result result;
	struct rmx_sdb_cmd last_cmd;
	enum rmx_step step;
	enum rmx_err error;
	u8 *tasks;
	u64 tr_dma, tm_dma;
	u32 capacity[3], pages, issued, answered, reads, writes, ocs, response, residual, segment;
	u32 reply_meta, reply_flags, reply_sense;
	u32 hpb_pages, hint_header, hint_counts;
	bool dma_owned, lists_stopped;
};

/* Private RAM disk manifest, big endian. Only order and geometry here.
 * The packager and host independently verify the actual GPT/LP/EROFS maps.
 * The authentication token is private to the RAM disk and this host.
 */
static inline bool rmx_plan_valid(const struct rmx_sdb_plan *p)
{
	const u32 *b = p->blocks, *a = p->lba;
	u32 i;

	if (!b[0] || !b[1] || b[2] < 1024 || b[2] == ~0U)
		return false;
	for (i = 0; i < 6; ++i)
		if (a[i] != i)
			return false;
	for (i = 6; i < 10; ++i)
		if (a[i] != b[2] - (14 - i))
			return false;
	if (a[10] != b[2] - 1 || a[11] <= a[5])
		return false;
	for (i = 11; i < RMX_SDB_PAGES; ++i)
		if (a[i] >= a[6] || (i > 11 && a[i] <= a[i - 1]))
			return false;
	/* Two geometry copies and the first page of each primary/backup LP slot. */
	return a[12] - a[11] == 1 && a[13] - a[12] == 1 &&
	       a[14] - a[13] == 16 && a[15] - a[14] == 16 && a[16] - a[15] == 16 &&
	       a[17] - a[16] >= 16 && a[18] - a[17] == 1 && a[19] - a[18] == 1;
}

static inline bool rmx_next_page(const void *ptr, u32 lba)
{
	const struct rmx_reader *r = ptr;

	if (!r || !r->dma_owned || !rmx_plan_valid(&r->plan) || r->pages >= RMX_SDB_PAGES ||
	    r->capacity[2] != r->plan.blocks[2] || r->plan.lba[r->pages] != lba)
		return false;
	if (r->pages < RMX_SDB_GPT_END)
		return r->step == RMX_IDENTIFIED;
	if (r->pages < RMX_SDB_LP_END)
		return r->step == RMX_GPT;
	return r->step == RMX_LP;
}

static inline bool rmx_memory_ok(const struct rmx_reader *r)
{
	const u64 areas[] = { r->tr_dma, r->tm_dma, r->io.ucd_dma, r->io.data_dma };
	unsigned int i, k;

	if (!rmx_sdb_areas(&r->io) || !r->tasks || ((__UINTPTR_TYPE__)r->tasks & 4095) ||
	    r->tasks == r->io.utrd || r->tasks == r->io.ucd || r->tasks == r->io.data ||
	    r->io.policy != r || r->io.read_allowed != rmx_next_page)
		return false;
	for (i = 0; i < 4; ++i) {
		if (areas[i] < 0x40000000ULL || areas[i] > 0xfffff000ULL || (areas[i] & 4095))
			return false;
		for (k = 0; k < i; ++k)
			if (areas[i] == areas[k])
				return false;
	}
	return true;
}

static inline u32 rmx_rd(struct rmx_reader *r, u32 reg)
{
	return r->hw.rd(r->hw.ctx, reg);
}

static inline void rmx_wr(struct rmx_reader *r, u32 reg, u32 val)
{
	r->writes++;
	r->hw.wr(r->hw.ctx, reg, val);
}

static inline void rmx_snap(struct rmx_reader *r, struct rmx_sdb_snapshot *s)
{
	s->cap = rmx_rd(r, RMX_CAP);
	s->ver = rmx_rd(r, RMX_VER);
	s->hce = rmx_rd(r, RMX_CE);
	s->hcs = rmx_rd(r, RMX_CS);
	s->ref = rmx_rd(r, RMX_REFCLK);
	s->ahit = rmx_rd(r, RMX_AH);
	s->ie = rmx_rd(r, RMX_IE);
	s->ag = rmx_rd(r, RMX_AG);
	s->tr = rmx_rd(r, RMX_TDB);
	s->tm = rmx_rd(r, RMX_MDB);
	s->tr_run = rmx_rd(r, RMX_TRS);
	s->tm_run = rmx_rd(r, RMX_MRS);
	s->is = rmx_rd(r, RMX_IS);
}

static inline enum rmx_err rmx_stable(struct rmx_reader *r, u32 run, bool inherited)
{
	struct rmx_sdb_snapshot a, *s = &r->last;

	if (!r->hw.powered(r->hw.ctx))
		return RMX_POWER;
	rmx_snap(r, &a);
	r->hw.pause_us(r->hw.ctx, 100);
	rmx_snap(r, s);
	if (!r->hw.powered(r->hw.ctx))
		return RMX_POWER;
	if (a.cap != s->cap || a.ver != s->ver || a.hcs != s->hcs || a.hce != s->hce ||
	    a.ref != s->ref || a.ahit != s->ahit || a.ie != s->ie || a.is != s->is ||
	    a.tr != s->tr || a.tm != s->tm || a.tr_run != s->tr_run || a.tm_run != s->tm_run ||
	    a.ag != s->ag)
		return RMX_UNSTABLE;
	if (s->ver != 0x200 || s->cap != r->boot.cap || s->ver != r->boot.ver ||
	    (s->cap & 0x4107001fU) != 0x0107001fU)
		return RMX_ID;
	if (s->hce != 1)
		return RMX_HCE;
	if (s->ref != 3)
		return RMX_REF;
	if ((s->hcs & 0x3f) != 15 || (s->hcs & ~0x70fU) || ((s->hcs >> 8) & 7) > 1)
		return RMX_HCS;
	if (r->step >= RMX_SURVEYED && (s->hcs != r->entry.hcs || s->ag != r->entry.ag))
		return RMX_UNSTABLE;
	if (s->ahit)
		return RMX_AHIT;
	if (s->tr || s->tm)
		return RMX_BUSY;
	if (s->tr_run != run || s->tm_run != run)
		return RMX_RUN;
	if ((s->ie & ~(inherited ? 0x31fffU : 0U)) || (s->ag & 0x80100000U))
		return RMX_IRQ;
	if (s->is & ~(inherited ? 0x711U : 0U))
		return RMX_INTERRUPT;
	return RMX_SUCCESS;
}

static inline bool rmx_bases(struct rmx_reader *r)
{
	return rmx_rd(r, RMX_TRH) == 0 && rmx_rd(r, RMX_TRL) == r->tr_dma &&
	       rmx_rd(r, RMX_TMH) == 0 && rmx_rd(r, RMX_TML) == r->tm_dma;
}

static inline bool rmx_idle_io(struct rmx_reader *r)
{
	return !rmx_rd(r, RMX_TDB) && !rmx_rd(r, RMX_MDB) && !rmx_rd(r, RMX_IS) &&
	       !rmx_rd(r, RMX_IE) && rmx_rd(r, RMX_CE) == 1;
}

static inline enum rmx_err rmx_stop_lists(struct rmx_reader *r)
{
	if (!rmx_idle_io(r))
		return RMX_BUSY;
	rmx_wr(r, RMX_TRS, 0);
	if (rmx_rd(r, RMX_TRS) || !rmx_idle_io(r))
		return RMX_STOP;
	rmx_wr(r, RMX_MRS, 0);
	if (rmx_rd(r, RMX_MRS) || !rmx_idle_io(r))
		return RMX_STOP;
	if (rmx_stable(r, 0, false))
		return RMX_STOP;
	r->lists_stopped = true;
	return RMX_SUCCESS;
}

static inline enum rmx_err rmx_claim(struct rmx_reader *r)
{
	enum rmx_err e = rmx_stable(r, 1, true);

	if (e)
		return e;
	if (r->entry.ie != r->last.ie || r->entry.is != r->last.is || r->entry.hcs != r->last.hcs)
		return RMX_UNSTABLE;
	if (!rmx_memory_ok(r) || !rmx_sdb_zero(r->io.utrd, 4096) ||
	    !rmx_sdb_zero(r->tasks, 4096) || !rmx_sdb_zero(r->io.ucd, 4096) ||
	    !rmx_sdb_zero(r->io.data, 4096))
		return RMX_MEMORY;
	if (r->last.ie)
		rmx_wr(r, RMX_IE, 0);
	if (rmx_rd(r, RMX_IE) || rmx_rd(r, RMX_IS) != r->last.is ||
	    rmx_rd(r, RMX_TDB) || rmx_rd(r, RMX_MDB))
		return RMX_IRQ;
	if (r->last.is)
		rmx_wr(r, RMX_IS, r->last.is);
	e = rmx_stop_lists(r);
	if (e)
		return e;
	/* Never copy, publish or dereference the previous base addresses. */
	r->hw.barrier_io(r->hw.ctx, true);
	rmx_wr(r, RMX_TRL, (u32)r->tr_dma);
	rmx_wr(r, RMX_TRH, 0);
	rmx_wr(r, RMX_TML, (u32)r->tm_dma);
	rmx_wr(r, RMX_TMH, 0);
	if (!rmx_bases(r) || rmx_stable(r, 0, false))
		return RMX_BASE;
	r->lists_stopped = false;
	rmx_wr(r, RMX_MRS, 1);
	if (rmx_rd(r, RMX_MRS) != 1 || !rmx_idle_io(r))
		return RMX_START;
	rmx_wr(r, RMX_TRS, 1);
	if (rmx_rd(r, RMX_TRS) != 1 || rmx_stable(r, 1, false) || !rmx_bases(r))
		return RMX_START;
	r->dma_owned = true;
	return RMX_SUCCESS;
}

static inline enum rmx_err rmx_issue(struct rmx_reader *r, enum rmx_sdb_op op, u32 lun, u32 lba)
{
	struct rmx_sdb_cmd cmd = { op, lun, lba };
	const volatile u8 *reply = r->io.ucd + 512;
	enum rmx_sdb_rc rc;
	enum rmx_err e;
	unsigned int i;
	u32 status;

	if (!r->dma_owned || r->lists_stopped || r->issued != r->answered || r->issued >= 48 ||
	    !rmx_memory_ok(r) || !rmx_sdb_zero(r->tasks, 4096))
		return RMX_MEMORY;
	if ((op == RMX_SDB_NOP && r->step != RMX_OWNED) ||
	    ((op == RMX_SDB_TUR || op == RMX_SDB_CAPACITY) && r->step != RMX_RESPONDING) ||
	    (op == RMX_SDB_READ && !rmx_next_page(r, lba)) ||
	    (op != RMX_SDB_NOP && op != RMX_SDB_TUR && op != RMX_SDB_CAPACITY && op != RMX_SDB_READ))
		return RMX_DESC;
	e = rmx_stable(r, 1, false);
	if (e)
		return e;
	if (!rmx_bases(r))
		return RMX_BASE;
	r->last_cmd = cmd;
	r->result = (struct rmx_sdb_result){ 0 };
	r->ocs = 15;
	r->response = 0;
	r->residual = 0;
	r->segment = 0;
	r->reply_meta = r->reply_flags = r->reply_sense = 0;
	if (!rmx_sdb_prepare(&r->io, &cmd) || !rmx_sdb_validate(&r->io, &cmd))
		return RMX_DESC;
	if (op == RMX_SDB_READ) {
		/* Detect an unchanged destination even for genuinely all-zero pages. */
		volatile u8 *dst = r->io.data;

		for (i = 0; i < 4096; i++)
			dst[i] = (u8)(i + 0xa5U + r->pages);
	}
	r->hw.barrier_io(r->hw.ctx, true);
	if (!rmx_idle_io(r) || !rmx_bases(r) || rmx_rd(r, RMX_TRS) != 1 ||
	    rmx_rd(r, RMX_CS) != r->entry.hcs || rmx_rd(r, RMX_AG) != r->entry.ag ||
	    rmx_rd(r, RMX_MRS) != 1 || rmx_rd(r, RMX_AH) || rmx_rd(r, RMX_REFCLK) != 3)
		return RMX_ABORT;
	r->issued++;
	if (op == RMX_SDB_READ)
		r->reads++;
	rmx_wr(r, RMX_TDB, 1);
	/* No outstanding DMA page is ever reclaimed, including on timeout.
	 * Do not attempt to cancel, reset, or clear a live doorbell.
	 */
	for (i = 0; i < 5000; i++) {
		u32 db = rmx_rd(r, RMX_TDB);

		status = rmx_rd(r, RMX_IS);
		if ((db & ~1U) || (status & ~1U) || rmx_rd(r, RMX_MDB)) {
			r->last.tr = db;
			r->last.is = status;
			return RMX_ABORT;
		}
		if (!db)
			break;
		r->hw.pause_us(r->hw.ctx, 100);
	}
	if (i == 5000) {
		r->last.tr = rmx_rd(r, RMX_TDB);
		r->last.is = rmx_rd(r, RMX_IS);
		return RMX_TIMEOUT;
	}
	r->hw.barrier_io(r->hw.ctx, false);
	r->ocs = rmx_sdb_le32(r->io.utrd + 8);
	r->response = ((u32)reply[0] << 24) | ((u32)reply[1] << 16) | ((u32)reply[6] << 8) | reply[7];
	r->residual = rmx_sdb_be32(reply + 12);
	r->segment = rmx_sdb_be16(reply + 10);
	r->reply_meta = rmx_sdb_be32(reply + 2);
	r->reply_flags = rmx_sdb_be16(reply + 8);
	r->reply_sense = rmx_sdb_be16(reply + 32);
	/* Retain the header of the most recent extended READ response only.
	 * Do not expose the region list, transfer buffers or DMA pointers.
	 */
	if (op == RMX_SDB_READ && r->reply_sense == 18 && r->segment == 20) {
		r->hint_header = rmx_sdb_be32(reply + 34);
		r->hint_counts = rmx_sdb_be16(reply + 38);
	}
	rc = rmx_sdb_complete_lu(&r->io, &cmd, &r->result,
				 op == RMX_SDB_READ ? r->capacity[2] : 0);
	if (rc == RMX_SDB_INVALID || !rmx_sdb_zero(r->tasks, 4096))
		return RMX_REPLY;
	status = rmx_rd(r, RMX_IS);
	if (status & ~1U)
		return RMX_INTERRUPT;
	if (status)
		rmx_wr(r, RMX_IS, 1);
	if (!rmx_bases(r) || !rmx_idle_io(r))
		return RMX_ABORT;
	e = rmx_stable(r, 1, false);
	if (e)
		return e;
	r->answered++;
	if (rc == RMX_SDB_OK && op == RMX_SDB_READ) {
		const volatile u8 *dst = r->io.data;

		for (i = 0; i < 4096; i++)
			if (dst[i] != (u8)(i + 0xa5U + r->pages))
				break;
		if (i == 4096)
			return RMX_DIGEST;
	}
	return rc == RMX_SDB_CHECK ? RMX_SCSI : RMX_SUCCESS;
}

static inline enum rmx_err rmx_discover(struct rmx_reader *r)
{
	unsigned int lun;

	for (lun = 0; lun < 3; ++lun) {
		unsigned int j;

		for (j = 0; j < 2; j++) {
			enum rmx_sdb_op op = j ? RMX_SDB_CAPACITY : RMX_SDB_TUR;
			enum rmx_err e = rmx_issue(r, op, lun, 0);

			/* One unit-attention retry after power on, never retry media reads. */
			if (e == RMX_SCSI && r->result.sense_key == 6 && r->result.asc == 0x29)
				e = rmx_issue(r, op, lun, 0);
			if (e)
				return e;
		}
		r->capacity[lun] = r->result.last_lba + 1;
		if (r->result.block_bytes != 4096 || r->capacity[lun] != r->plan.blocks[lun])
			return RMX_CAPACITY;
	}
	return RMX_SUCCESS;
}

static inline enum rmx_err rmx_batch(struct rmx_reader *r, u32 first, u32 end)
{
	if (r->pages != first || r->reads != first || end > RMX_SDB_PAGES)
		return RMX_PLAN;
	while (r->pages < end) {
		u32 lba = r->plan.lba[r->pages];
		enum rmx_err e = rmx_issue(r, RMX_SDB_READ, 2, lba);

		if (e)
			return e;
		if (!r->hw.digest(r->hw.ctx, r->pages, lba, r->io.data))
			return RMX_DIGEST;
		if (r->result.hpb_update)
			r->hpb_pages |= 1U << r->pages;
		r->pages++;
	}
	return RMX_SUCCESS;
}

/* Every stage needs a separate authenticated host request. Failure is terminal.
 * A clean STOP before the final batch is also permitted.
 */
static inline bool rmx_step_allowed(const struct rmx_reader *r, enum rmx_step target)
{
	if (r->error || r->step < RMX_ARMED || r->step >= RMX_STOPPED)
		return false;
	return target == r->step + 1 ||
	       (target == RMX_STOPPED && r->step >= RMX_OWNED && r->dma_owned);
}

static inline bool rmx_advance(struct rmx_reader *r, enum rmx_step target)
{
	enum rmx_err e;

	if (!rmx_step_allowed(r, target))
		return false;
	if (!rmx_plan_valid(&r->plan))
		e = RMX_PLAN;
	else switch (target) {
	case RMX_SURVEYED:
		e = rmx_stable(r, 1, true);
		r->entry = r->last;
		break;
	case RMX_OWNED:
		e = rmx_claim(r);
		break;
	case RMX_RESPONDING:
		e = rmx_issue(r, RMX_SDB_NOP, 0, 0);
		break;
	case RMX_IDENTIFIED:
		e = rmx_discover(r);
		break;
	case RMX_GPT:
		e = rmx_batch(r, 0, RMX_SDB_GPT_END);
		break;
	case RMX_LP:
		e = rmx_batch(r, RMX_SDB_GPT_END, RMX_SDB_LP_END);
		break;
	case RMX_SYSTEM:
		e = rmx_batch(r, RMX_SDB_LP_END, RMX_SDB_PAGES);
		break;
	case RMX_STOPPED:
		e = rmx_stable(r, 1, false);
		if (!e && (!rmx_bases(r) || r->issued != r->answered))
			e = RMX_ABORT;
		if (!e)
			e = rmx_stop_lists(r);
		if (!e)
			r->dma_owned = false;
		break;
	default:
		return false;
	}
	r->error = e;
	r->step = e ? RMX_FAILED : target;
	return !e;
}
#endif
