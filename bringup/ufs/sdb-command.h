/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_SDB_COMMAND_H
#define RMX_SDB_COMMAND_H

/*
 * One polled UFSHCI 2.0 single-doorbell slot. No MMIO, SCSI registration,
 * user CDBs or raw request interface. Include after u8/u16/u32/u64 and bool.
 *
 * The serialized caller owns four separate coherent pages for the lifetime
 * of the controller (UTRL, UTMRL, UCD and data). The controller must be
 * quiescent before prepare(). Validate the lists, DMA allocation and live
 * controller state separately. Call validate() exactly once immediately
 * before dma_wmb() and ringing bit 0. After completion and dma_rmb(), call
 * complete(). Only OK allows the requested data to be consumed. Never reuse
 * or release this allocation after a timeout or ambiguous completion.
 */
#ifndef RMX_SDB_ALLOW_SET_INIT
#define RMX_SDB_ALLOW_SET_INIT 0
#endif
#if RMX_SDB_ALLOW_SET_INIT != 0 && RMX_SDB_ALLOW_SET_INIT != 1
#error RMX_SDB_ALLOW_SET_INIT must be 0 or 1
#endif

enum rmx_sdb_op {
	RMX_SDB_NOP, RMX_SDB_GET_INIT, RMX_SDB_SET_INIT, RMX_SDB_TUR,
	RMX_SDB_SENSE, RMX_SDB_INQUIRY, RMX_SDB_CAPACITY, RMX_SDB_READ
};

enum rmx_sdb_rc {
	RMX_SDB_OK = 0, RMX_SDB_CHECK, RMX_SDB_INVALID
};

struct rmx_sdb_cmd {
	enum rmx_sdb_op op;
	u32 lun, lba;
};

struct rmx_sdb_io {
	u8 *utrd, *ucd, *data;
	u64 ucd_dma, data_dma;
	bool (*read_allowed)(const void *policy, u32 lba);
	const void *policy;
	bool *init_consumed; /* optional one-shot latch, never placed in DMA */
};

struct rmx_sdb_result {
	u32 last_lba, block_bytes, init_flag, sense_key, asc, ascq, status;
	bool hpb_update;
};

static inline u32 rmx_sdb_be32(const volatile u8 *p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static inline u32 rmx_sdb_le32(const volatile u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline u16 rmx_sdb_be16(const volatile u8 *p)
{
	return ((u16)p[0] << 8) | p[1];
}

static inline void rmx_sdb_set_le32(volatile u8 *p, u32 v)
{
	p[0] = (u8)v;
	p[1] = (u8)(v >> 8);
	p[2] = (u8)(v >> 16);
	p[3] = (u8)(v >> 24);
}

static inline void rmx_sdb_set_be32(volatile u8 *p, u32 v)
{
	p[0] = (u8)(v >> 24);
	p[1] = (u8)(v >> 16);
	p[2] = (u8)(v >> 8);
	p[3] = (u8)v;
}

static inline bool rmx_sdb_zero(const volatile u8 *p, u32 n)
{
	while (n--)
		if (*p++)
			return false;
	return true;
}

/* The caller also checks both list DMA pages against these two pages. */
static inline bool rmx_sdb_areas(const struct rmx_sdb_io *io)
{
	if (!io || !io->utrd || !io->ucd || !io->data ||
	    !io->ucd_dma || !io->data_dma || io->ucd_dma == io->data_dma ||
	    ((io->ucd_dma | io->data_dma) & 4095) ||
	    (io->ucd_dma | io->data_dma) > 0xfffff000ULL)
		return false;
	if (((__UINTPTR_TYPE__)io->utrd | (__UINTPTR_TYPE__)io->ucd |
	     (__UINTPTR_TYPE__)io->data) & 4095)
		return false;
	/* Clearing or completing a DMA page must never reset the one-shot latch. */
	if (io->init_consumed) {
		__UINTPTR_TYPE__ page = (__UINTPTR_TYPE__)io->init_consumed >> 12;

		if (page == ((__UINTPTR_TYPE__)io->utrd >> 12) ||
		    page == ((__UINTPTR_TYPE__)io->ucd >> 12) ||
		    page == ((__UINTPTR_TYPE__)io->data >> 12))
			return false;
	}
	return io->utrd != io->ucd && io->utrd != io->data && io->ucd != io->data;
}

/* Return signed length so that a denied operation is distinct from TUR. */
static inline int rmx_sdb_length(const struct rmx_sdb_io *io, const struct rmx_sdb_cmd *cmd)
{
	if (!cmd || cmd->lun > 2 || (cmd->op != RMX_SDB_READ && cmd->lba))
		return -1;
	switch (cmd->op) {
	case RMX_SDB_NOP:
	case RMX_SDB_GET_INIT:
		return cmd->lun ? -1 : 0;
	case RMX_SDB_SET_INIT:
		return RMX_SDB_ALLOW_SET_INIT && !cmd->lun && io->init_consumed ? 0 : -1;
	case RMX_SDB_TUR:
		return 0;
	case RMX_SDB_SENSE:
		return 18;
	case RMX_SDB_INQUIRY:
		return 36;
	case RMX_SDB_CAPACITY:
		return 8;
	case RMX_SDB_READ:
		if (cmd->lun != 2 || cmd->lba == 0xffffffffU || !io->read_allowed ||
		    !io->read_allowed(io->policy, cmd->lba))
			return -1;
		return 4096;
	default:
		return -1;
	}
}

static inline bool rmx_sdb_prepare(const struct rmx_sdb_io *io, const struct rmx_sdb_cmd *cmd)
{
	volatile u8 *d, *q, *p, *data;
	int n;
	u32 i;

	if (!rmx_sdb_areas(io))
		return false;
	d = io->utrd;
	q = io->ucd;
	p = q + 1024;
	data = io->data;
	for (i = 0; i < 4096; ++i) {
		d[i] = 0;
		q[i] = 0;
		data[i] = 0;
	}
	d[8] = 0x0f; /* OCS_INVALID_COMMAND_STATUS */
	n = rmx_sdb_length(io, cmd);
	if (n < 0 || (cmd->op == RMX_SDB_SET_INIT && *io->init_consumed))
		return false;

	/* CT=UFS storage, interrupt requested, DD=none or device-to-host. */
	d[3] = n ? 0x15 : 0x11;
	rmx_sdb_set_le32(d + 16, (u32)io->ucd_dma);
	d[24] = 128; /* length and offsets in 32-bit words */
	d[26] = 128;
	d[31] = 1; /* PRDT offset 256 */
	if (n) {
		d[28] = 1;
		rmx_sdb_set_le32(p, (u32)io->data_dma);
		/* DBC is the padded size minus one. CDB and UPIU stay unpadded. */
		rmx_sdb_set_le32(p + 12, ((u32)n - 1) | 3U);
	}
	if (cmd->op == RMX_SDB_NOP)
		return true;
	if (cmd->op == RMX_SDB_GET_INIT || cmd->op == RMX_SDB_SET_INIT) {
		q[0] = 0x16;
		q[5] = cmd->op == RMX_SDB_GET_INIT ? 0x01 : 0x81;
		q[12] = cmd->op == RMX_SDB_GET_INIT ? 0x05 : 0x06;
		q[13] = 1;
		return true;
	}
	q[0] = 1; /* COMMAND, simple task, tag 0, SCSI */
	q[1] = n ? 0x40 : 0;
	q[2] = (u8)cmd->lun;
	rmx_sdb_set_be32(q + 12, (u32)n);
	switch (cmd->op) {
	case RMX_SDB_TUR:
		break;
	case RMX_SDB_SENSE:
	case RMX_SDB_INQUIRY:
		q[16] = cmd->op == RMX_SDB_SENSE ? 0x03 : 0x12;
		q[20] = (u8)n;
		break;
	case RMX_SDB_CAPACITY:
		q[16] = 0x25;
		break;
	case RMX_SDB_READ:
		q[16] = 0x28;
		rmx_sdb_set_be32(q + 18, cmd->lba);
		q[24] = 1; /* one logical block */
		break;
	default:
		return false;
	}
	return true;
}

/* Check the actual serialized bytes. No caller-supplied opcode, size or flag. */
static inline bool rmx_sdb_request(const volatile u8 *q, const struct rmx_sdb_cmd *cmd, u32 n)
{
	const volatile u8 *c = q + 16;

	if (cmd->op == RMX_SDB_NOP)
		return rmx_sdb_zero(q, 32);
	if (cmd->op == RMX_SDB_GET_INIT || cmd->op == RMX_SDB_SET_INIT) {
		bool set = cmd->op == RMX_SDB_SET_INIT;

		return rmx_sdb_be32(q) == 0x16000000U &&
			rmx_sdb_be32(q + 4) == (set ? 0x00810000U : 0x00010000U) &&
			!rmx_sdb_be32(q + 8) &&
			rmx_sdb_be32(q + 12) == (set ? 0x06010000U : 0x05010000U) &&
			rmx_sdb_zero(q + 16, 16);
	}
	if (q[0] != 1 || q[1] != (n ? 0x40 : 0) || q[2] != cmd->lun ||
	    !rmx_sdb_zero(q + 3, 9) || rmx_sdb_be32(q + 12) != n)
		return false;
	switch (cmd->op) {
	case RMX_SDB_TUR:
		return rmx_sdb_zero(c, 16);
	case RMX_SDB_SENSE:
		return rmx_sdb_be32(c) == 0x03000000U && c[4] == 18 && rmx_sdb_zero(c + 5, 11);
	case RMX_SDB_INQUIRY:
		return rmx_sdb_be32(c) == 0x12000000U && c[4] == 36 && rmx_sdb_zero(c + 5, 11);
	case RMX_SDB_CAPACITY:
		return c[0] == 0x25 && rmx_sdb_zero(c + 1, 15);
	case RMX_SDB_READ:
		return c[0] == 0x28 && !c[1] && rmx_sdb_be32(c + 2) == cmd->lba &&
			!c[6] && rmx_sdb_be16(c + 7) == 1 && rmx_sdb_zero(c + 9, 7);
	default:
		return false;
	}
}

static inline bool rmx_sdb_descriptor(const struct rmx_sdb_io *io, const struct rmx_sdb_cmd *cmd,
				      u32 n, bool done)
{
	const volatile u8 *d = io->utrd, *q = io->ucd, *p = q + 1024;
	u32 padded = (n + 3U) & ~3U;

	if (rmx_sdb_le32(d) != (n ? 0x15000000U : 0x11000000U) ||
	    rmx_sdb_le32(d + 4) || rmx_sdb_le32(d + 8) != (done ? 0U : 15U) ||
	    rmx_sdb_le32(d + 12) || rmx_sdb_le32(d + 16) != io->ucd_dma ||
	    rmx_sdb_le32(d + 20) || rmx_sdb_le32(d + 24) != 0x00800080U ||
	    rmx_sdb_le32(d + 28) != (n ? 0x01000001U : 0x01000000U))
		return false;
	if (n && (rmx_sdb_le32(p) != io->data_dma || !rmx_sdb_zero(p + 4, 8) ||
		  rmx_sdb_le32(p + 12) != padded - 1))
		return false;
	if (!n && !rmx_sdb_zero(p, 16))
		return false;
	if (!rmx_sdb_request(q, cmd, n) || !rmx_sdb_zero(d + 32, 4096 - 32) ||
	    !rmx_sdb_zero(q + 32, 512 - 32) || !rmx_sdb_zero(p + 16, 4096 - 1040))
		return false;
	if (!done)
		return rmx_sdb_zero(q + 512, 512) && rmx_sdb_zero(io->data, 4096);
	return rmx_sdb_zero(io->data + padded, 4096 - padded);
}

static inline bool rmx_sdb_validate(const struct rmx_sdb_io *io, const struct rmx_sdb_cmd *cmd)
{
	int n;

	if (!rmx_sdb_areas(io))
		return false;
	n = rmx_sdb_length(io, cmd);
	if (n < 0 || !rmx_sdb_descriptor(io, cmd, (u32)n, false))
		return false;
	if (cmd->op == RMX_SDB_SET_INIT) {
		if (*io->init_consumed)
			return false;
		*io->init_consumed = true;
	}
	return true;
}

static inline bool rmx_sdb_sense(const volatile u8 *p, u32 n, struct rmx_sdb_result *r)
{
	u8 code;

	if (n < 8 || n > 18)
		return false;
	code = p[0] & 0x7f;
	if (code == 0x70 || code == 0x71) {
		if (n < 14 || p[7] < 6)
			return false;
		r->sense_key = p[2] & 0x0f;
		r->asc = p[12];
		r->ascq = p[13];
		return true;
	}
	if (p[0] != 0x72 && p[0] != 0x73)
		return false;
	r->sense_key = p[1] & 0x0f;
	r->asc = p[2];
	r->ascq = p[3];
	return true;
}

/* The UFS HPB region update occupies the sense area of a GOOD response.
 * Accept only the fixed 16 MiB region / one subregion geometry. The byte
 * after the operation is reserved on legacy devices and a LU on newer ones.
 * Only counted slots have meaning. Hints never supply a read address, cause
 * a mapping request, alter a CDB or enable an HPB command.
 */
static inline bool rmx_sdb_region_update(const volatile u8 *p, u32 lun, u32 blocks)
{
	u32 active = p[4], inactive = p[5], i;

	if (!blocks || lun != 2 || p[0] != 0x80 || p[1] != 0x10 || p[2] != 1 ||
	    (p[3] && p[3] != lun) || active > 2 || inactive > 2 || !(active | inactive))
		return false;
	for (i = 0; i < active; ++i) {
		const volatile u8 *entry = p + 6 + 4 * i;

		if ((u32)rmx_sdb_be16(entry) > (blocks - 1) / 4096 || rmx_sdb_be16(entry + 2))
			return false;
	}
	for (i = 0; i < inactive; ++i)
		if ((u32)rmx_sdb_be16(p + 14 + 2 * i) > (blocks - 1) / 4096)
			return false;
	return true;
}

static inline enum rmx_sdb_rc rmx_sdb_complete_lu(const struct rmx_sdb_io *io,
				const struct rmx_sdb_cmd *cmd, struct rmx_sdb_result *r, u32 blocks)
{
	const volatile u8 *rsp, *data;
	u32 seg, resid, sense;
	int n;

	if (!r)
		return RMX_SDB_INVALID;
	*r = (struct rmx_sdb_result){ 0 };
	if (!rmx_sdb_areas(io))
		return RMX_SDB_INVALID;
	n = rmx_sdb_length(io, cmd);
	if (n < 0 || !rmx_sdb_descriptor(io, cmd, (u32)n, true))
		return RMX_SDB_INVALID;
	rsp = io->ucd + 512;
	data = io->data;
	/* Check transaction, tag, LUN, IID, EHS and exception indication. */
	if (rsp[2] != cmd->lun || rsp[3] || rsp[4] || rsp[8] || rsp[9])
		return RMX_SDB_INVALID;
	if (cmd->op == RMX_SDB_NOP)
		return rsp[0] == 0x20 && rmx_sdb_zero(rsp + 1, 511) ? RMX_SDB_OK : RMX_SDB_INVALID;
	if (cmd->op == RMX_SDB_GET_INIT || cmd->op == RMX_SDB_SET_INIT) {
		bool set = cmd->op == RMX_SDB_SET_INIT;

		if ((set && !*io->init_consumed) || rsp[0] != 0x36 || rsp[1] ||
		    rsp[5] != (set ? 0x81 : 1) || !rmx_sdb_zero(rsp + 6, 6) ||
		    rsp[12] != (set ? 6 : 5) || rsp[13] != 1 ||
		    !rmx_sdb_zero(rsp + 14, 9) || rsp[23] > 1 || !rmx_sdb_zero(rsp + 24, 488))
			return RMX_SDB_INVALID;
		r->init_flag = rsp[23];
		return RMX_SDB_OK;
	}
	if (rsp[0] != 0x21 || rsp[5] || rsp[6] > 1 || (rsp[1] & ~0x20U) ||
	    !rmx_sdb_zero(rsp + 16, 16))
		return RMX_SDB_INVALID;
	seg = rmx_sdb_be16(rsp + 10);
	resid = rmx_sdb_be32(rsp + 12);
	sense = rmx_sdb_be16(rsp + 32);
	if (sense > 18 || (seg != sense + 2 && (seg || sense)) ||
	    !rmx_sdb_zero(rsp + 34 + sense, 512 - 34 - sense) ||
	    resid > (u32)n || (!!rsp[1] != !!resid))
		return RMX_SDB_INVALID;
	r->status = rsp[7];
	if (r->status == 2) {
		if (sense && !rmx_sdb_sense(rsp + 34, sense, r))
			return RMX_SDB_INVALID;
		return RMX_SDB_CHECK; /* never consume data on CHECK CONDITION */
	}
	if (rsp[6] || r->status)
		return RMX_SDB_INVALID;
	if (sense) {
		if (cmd->op != RMX_SDB_READ || cmd->lba >= blocks || rsp[1] || resid ||
		    seg != 20 || sense != 18 || !rmx_sdb_region_update(rsp + 34, cmd->lun, blocks))
			return RMX_SDB_INVALID;
		r->hpb_update = true;
	}
	if (cmd->op == RMX_SDB_SENSE)
		return rmx_sdb_sense(data, 18 - resid, r) ? RMX_SDB_OK : RMX_SDB_INVALID;
	if (rsp[1] || resid)
		return RMX_SDB_INVALID;
	if (cmd->op == RMX_SDB_INQUIRY && (data[0] || data[4] < 31))
		return RMX_SDB_INVALID;
	if (cmd->op == RMX_SDB_CAPACITY) {
		u32 last = rmx_sdb_be32(data);
		u32 size = rmx_sdb_be32(data + 4);

		if (!last || last == 0xffffffffU || size != 4096)
			return RMX_SDB_INVALID;
		r->last_lba = last;
		r->block_bytes = size;
	}
	return RMX_SDB_OK;
}

/* Standalone callers that have not verified the LU capacity stay strict. */
static inline enum rmx_sdb_rc rmx_sdb_complete(const struct rmx_sdb_io *io,
				const struct rmx_sdb_cmd *cmd, struct rmx_sdb_result *r)
{
	return rmx_sdb_complete_lu(io, cmd, r, 0);
}
#endif
