/* SPDX-License-Identifier: GPL-2.0-only */
/* Host-only. Build with and without -DRMX_SDB_ALLOW_SET_INIT=1. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#include "sdb-command.h"

#ifdef NDEBUG
#error Assertions are part of this test
#endif

static _Alignas(4096) u8 desc[4096], ucd[4096], data[4096];
static bool consumed;
static u32 lba = 0x12345678;
static u32 corruptions, pairs;
static bool allow(const void *ctx, u32 block)
{
	return ctx == &lba && block == lba;
}

static const struct rmx_sdb_io io = {
	.utrd = desc, .ucd = ucd, .data = data,
	.ucd_dma = 0x01234000, .data_dma = 0x0abcd000,
	.read_allowed = allow, .policy = &lba, .init_consumed = &consumed
};
static const struct rmx_sdb_cmd nop = { RMX_SDB_NOP, 0, 0 };
static const struct rmx_sdb_cmd init = { RMX_SDB_GET_INIT, 0, 0 };
static const struct rmx_sdb_cmd set = { RMX_SDB_SET_INIT, 0, 0 };
static const struct rmx_sdb_cmd tur = { RMX_SDB_TUR, 1, 0 };
static const struct rmx_sdb_cmd sense = { RMX_SDB_SENSE, 0, 0 };
static const struct rmx_sdb_cmd inquiry = { RMX_SDB_INQUIRY, 1, 0 };
static const struct rmx_sdb_cmd capacity = { RMX_SDB_CAPACITY, 2, 0 };
static const struct rmx_sdb_cmd block = { RMX_SDB_READ, 2, 0x12345678 };

static void reject(struct rmx_sdb_io cfg, struct rmx_sdb_cmd cmd)
{
	struct rmx_sdb_result r;

	assert(!rmx_sdb_prepare(&cfg, &cmd));
	assert(!rmx_sdb_validate(&cfg, &cmd));
	assert(rmx_sdb_complete(&cfg, &cmd, &r) == RMX_SDB_INVALID);
}

static void invalid_areas(void)
{
	struct rmx_sdb_io x;
	struct rmx_sdb_result r;
	const u64 bad[] = { 0, 1, 8191, 0x100000000ULL, UINT64_MAX - 4095 };
	u32 i;

	assert(!rmx_sdb_prepare(NULL, &nop));
	assert(!rmx_sdb_prepare(&io, NULL));
	assert(!rmx_sdb_validate(NULL, &nop));
	assert(!rmx_sdb_validate(&io, NULL));
	assert(rmx_sdb_complete(NULL, &nop, &r) == RMX_SDB_INVALID);
	assert(rmx_sdb_complete(&io, NULL, &r) == RMX_SDB_INVALID);
	assert(rmx_sdb_complete(&io, &nop, NULL) == RMX_SDB_INVALID);
	for (i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
		x = io;
		x.ucd_dma = bad[i];
		reject(x, block);
		x = io;
		x.data_dma = bad[i];
		reject(x, block);
	}
	x = io;
	x.data_dma = 0xfffff000ULL;
	assert(rmx_sdb_prepare(&x, &block) && rmx_sdb_validate(&x, &block));
	assert(!rmx_sdb_validate(&io, &block));
	x = io;
	x.ucd_dma = x.data_dma;
	reject(x, nop);
	x = io;
	x.utrd = ucd;
	reject(x, nop);
	x = io;
	x.data = desc;
	reject(x, nop);
	x = io;
	x.data = ucd;
	reject(x, nop);
	x = io;
	x.ucd = NULL;
	reject(x, nop);
	x = io;
	x.utrd++;
	reject(x, nop);
	x = io;
	x.read_allowed = NULL;
	reject(x, block);
	x = io;
	x.policy = NULL;
	reject(x, block);
	x = io;
	x.init_consumed = NULL;
	reject(x, set);
	x.init_consumed = (bool *)(void *)(x.utrd + 4095);
	reject(x, set);
	x.init_consumed = (bool *)(void *)(x.ucd + 12);
	reject(x, set);
	x.init_consumed = (bool *)(void *)x.data;
	reject(x, set);
}

static void flip(u8 *p, u32 n, const struct rmx_sdb_cmd *cmd)
{
	u32 i, j;

	for (i = 0; i < n; ++i) {
		for (j = 0; j < 8; ++j) {
			p[i] ^= (u8)(1U << j);
			assert(!rmx_sdb_validate(&io, cmd));
			assert(!consumed);
			p[i] ^= (u8)(1U << j);
			++corruptions;
		}
	}
}

/* Compare against fixed serialized vectors independent of the builder. */
static void vector(const struct rmx_sdb_cmd *cmd, const u8 *req, u8 dbc_low, u8 dbc_high)
{
	bool in = dbc_low != 0;
	const u8 expected[32] = {
		[3] = in ? 0x15 : 0x11, [8] = 0x0f,
		[17] = 0x40, [18] = 0x23, [19] = 1,
		[24] = 0x80, [26] = 0x80, [28] = in, [31] = 1
	};
	const u8 prd[16] = {
		[1] = in ? 0xd0 : 0, [2] = in ? 0xbc : 0, [3] = in ? 0x0a : 0,
		[12] = dbc_low, [13] = dbc_high
	};

	consumed = false;
	memset(desc, 0xcc, sizeof(desc));
	memset(ucd, 0xdd, sizeof(ucd));
	memset(data, 0xee, sizeof(data));
	assert(rmx_sdb_prepare(&io, cmd));
	assert(!memcmp(desc, expected, sizeof(expected)));
	assert(!memcmp(ucd, req, 32));
	assert(!memcmp(ucd + 1024, prd, sizeof(prd)));
	flip(desc, 32, cmd);
	flip(ucd, 32, cmd);
	flip(ucd + 1024, 16, cmd);
	flip(desc + 32, 1, cmd);
	flip(desc + 4095, 1, cmd);
	flip(ucd + 511, 2, cmd);
	flip(ucd + 1023, 1, cmd);
	flip(ucd + 1040, 1, cmd);
	flip(ucd + 4095, 1, cmd);
	flip(data, 1, cmd);
	flip(data + 4095, 1, cmd);
	assert(rmx_sdb_validate(&io, cmd));
	assert(consumed == (cmd->op == RMX_SDB_SET_INIT));
}

static void vectors(void)
{
	vector(&nop, (u8[32]){ 0 }, 0, 0);
	vector(&init, (u8[32]){ [0]=0x16, [5]=1, [12]=5, [13]=1 }, 0, 0);
	if (RMX_SDB_ALLOW_SET_INIT) {
		vector(&set, (u8[32]){ [0]=0x16, [5]=0x81, [12]=6, [13]=1 }, 0, 0);
		assert(!rmx_sdb_validate(&io, &set));
	}
	reject(io, set);
	vector(&tur, (u8[32]){ [0]=1, [2]=1 }, 0, 0);
	vector(&sense, (u8[32]){ [0]=1, [1]=0x40, [15]=18, [16]=3, [20]=18 }, 19, 0);
	vector(&inquiry, (u8[32]){ [0]=1, [1]=0x40, [2]=1, [15]=36, [16]=0x12, [20]=36 }, 35, 0);
	vector(&capacity, (u8[32]){ [0]=1, [1]=0x40, [2]=2, [15]=8, [16]=0x25 }, 7, 0);
	vector(&block, (u8[32]){ [0]=1, [1]=0x40, [2]=2, [14]=0x10, [16]=0x28,
		[18]=0x12, [19]=0x34, [20]=0x56, [21]=0x78, [24]=1 }, 0xff, 15);
}

static void sweep(const struct rmx_sdb_cmd *cmd, u8 *a, u8 *b)
{
	u32 i, j;
	u8 x, y;

	assert(rmx_sdb_prepare(&io, cmd));
	x = *a;
	y = *b;
	for (i = 0; i < 256; ++i) {
		for (j = 0; j < 256; ++j) {
			*a = (u8)i;
			*b = (u8)j;
			assert(rmx_sdb_validate(&io, cmd) == (i == x && j == y));
			++pairs;
		}
	}
}

static void policies(void)
{
	struct rmx_sdb_cmd c;
	u32 i, j;

	for (i = 0; i < 256; ++i) {
		for (j = RMX_SDB_TUR; j <= RMX_SDB_CAPACITY; ++j) {
			c = (struct rmx_sdb_cmd){ (enum rmx_sdb_op)j, i, 0 };
			if (i <= 2) {
				assert(rmx_sdb_prepare(&io, &c));
				assert(rmx_sdb_validate(&io, &c));
			} else {
				reject(io, c);
			}
			c.lba = 1;
			reject(io, c);
		}
		c = block;
		c.lun = i;
		if (i != 2)
			reject(io, c);
		c = nop;
		c.lun = i + 1;
		reject(io, c);
		c = init;
		c.lun = i + 1;
		reject(io, c);
		if (i > RMX_SDB_READ)
			reject(io, (struct rmx_sdb_cmd){ (enum rmx_sdb_op)i, 0, 0 });
	}
	c = block;
	c.lba ^= 1;
	reject(io, c);
	c.lba = UINT32_MAX;
	reject(io, c);
	assert(rmx_sdb_prepare(&io, &block));
	lba++;
	assert(!rmx_sdb_validate(&io, &block));
	lba--;
	sweep(&block, ucd + 16, ucd + 17); /* CDB opcode and control bits */
	sweep(&block, desc + 3, ucd + 1);   /* DD and UPIU flags */
	sweep(&block, ucd + 23, ucd + 24);  /* READ(10) block count */
	sweep(&block, ucd, ucd + 2);        /* transaction and LUN */
	sweep(&init, ucd + 5, ucd + 12);    /* query function and opcode */
	sweep(&init, ucd + 13, ucd + 14);   /* IDN and index */
	sweep(&init, ucd + 15, ucd + 11);   /* selector and data length */
}

static u8 *start(const struct rmx_sdb_cmd *cmd)
{
	struct rmx_sdb_result r;
	u8 *rsp = ucd + 512;

	assert(rmx_sdb_prepare(&io, cmd));
	assert(rmx_sdb_validate(&io, cmd));
	assert(rmx_sdb_complete(&io, cmd, &r) == RMX_SDB_INVALID);
	desc[8] = 0;
	assert(rmx_sdb_complete(&io, cmd, &r) == RMX_SDB_INVALID);
	rsp[0] = 0x21;
	rsp[2] = (u8)cmd->lun;
	return rsp;
}

static void responses(void)
{
	struct rmx_sdb_result r;
	u8 *p;
	u32 i;

	p = start(&nop);
	p[0] = 0x20;
	assert(rmx_sdb_complete(&io, &nop, &r) == RMX_SDB_OK);
	p[3] = 1;
	assert(rmx_sdb_complete(&io, &nop, &r) == RMX_SDB_INVALID);
	p = start(&init);
	p[0] = 0x36;
	p[5] = p[13] = 1;
	p[12] = 5;
	for (i = 0; i <= 255; ++i) {
		p[23] = (u8)i;
		if (i <= 1) {
			assert(rmx_sdb_complete(&io, &init, &r) == RMX_SDB_OK);
			assert(r.init_flag == i);
		} else {
			assert(rmx_sdb_complete(&io, &init, &r) == RMX_SDB_INVALID);
		}
	}
	p[23] = 0;
	p[12] = p[13] = 0; /* missing READ FLAG echo in older QEMU */
	assert(rmx_sdb_complete(&io, &init, &r) == RMX_SDB_INVALID);
	p[12] = 5;
	p[13] = 1;
	p[6] = 0xf8;
	assert(rmx_sdb_complete(&io, &init, &r) == RMX_SDB_INVALID);
	p[6] = 0;
	p[13] = 2;
	assert(rmx_sdb_complete(&io, &init, &r) == RMX_SDB_INVALID);
	if (RMX_SDB_ALLOW_SET_INIT) {
		consumed = false;
		p = start(&set);
		p[0] = 0x36;
		p[5] = 0x81;
		p[12] = 6;
		p[13] = 1;
		assert(rmx_sdb_complete(&io, &set, &r) == RMX_SDB_OK);
		reject(io, set);
	}
	p = start(&tur);
	assert(rmx_sdb_complete(&io, &tur, &r) == RMX_SDB_OK);
	p[7] = 2;
	assert(rmx_sdb_complete(&io, &tur, &r) == RMX_SDB_CHECK && r.status == 2);
	p[11] = 20;
	p[33] = 18;
	p[34] = 0x70;
	p[36] = 6;
	p[41] = 10;
	p[46] = 0x29;
	assert(rmx_sdb_complete(&io, &tur, &r) == RMX_SDB_CHECK && r.sense_key == 6 && r.asc == 0x29);
	p[10] = 20;
	p[11] = 0;
	assert(rmx_sdb_complete(&io, &tur, &r) == RMX_SDB_INVALID);
	p[10] = 0;
	p[11] = 20;
	p[33]++;
	assert(rmx_sdb_complete(&io, &tur, &r) == RMX_SDB_INVALID);
	p[33]--;
	p[7] = 0;
	assert(rmx_sdb_complete(&io, &tur, &r) == RMX_SDB_INVALID);
	p = start(&sense);
	data[0] = 0x70;
	data[2] = 2;
	data[7] = 10;
	data[12] = 4;
	data[13] = 1;
	assert(rmx_sdb_complete(&io, &sense, &r) == RMX_SDB_OK);
	assert(r.sense_key == 2 && r.asc == 4 && r.ascq == 1);
	p[1] = 0x20;
	p[15] = 10;
	assert(rmx_sdb_complete(&io, &sense, &r) == RMX_SDB_INVALID);
	data[0] = 0x72;
	data[1] = 5;
	data[2] = 0x20;
	data[7] = 0;
	assert(rmx_sdb_complete(&io, &sense, &r) == RMX_SDB_OK && r.sense_key == 5 && r.asc == 0x20);
	p[1] = 0;
	assert(rmx_sdb_complete(&io, &sense, &r) == RMX_SDB_INVALID);
	p[1] = 0x20;
	p[15] = 0;
	assert(rmx_sdb_complete(&io, &sense, &r) == RMX_SDB_INVALID);
	p[15] = 19;
	assert(rmx_sdb_complete(&io, &sense, &r) == RMX_SDB_INVALID);
	p = start(&inquiry);
	assert(rmx_sdb_complete(&io, &inquiry, &r) == RMX_SDB_INVALID);
	data[4] = 31;
	assert(rmx_sdb_complete(&io, &inquiry, &r) == RMX_SDB_OK);
	data[0] = 0x7f;
	assert(rmx_sdb_complete(&io, &inquiry, &r) == RMX_SDB_INVALID);
	data[0] = 0;
	p[15] = 1;
	assert(rmx_sdb_complete(&io, &inquiry, &r) == RMX_SDB_INVALID);
	p = start(&capacity);
	data[2] = data[3] = 255;
	data[6] = 16;
	assert(rmx_sdb_complete(&io, &capacity, &r) == RMX_SDB_OK);
	assert(r.last_lba == 65535 && r.block_bytes == 4096);
	data[6] = 2;
	assert(rmx_sdb_complete(&io, &capacity, &r) == RMX_SDB_INVALID);
	assert(!r.last_lba && !r.block_bytes);
	data[6] = 16;
	data[0] = data[1] = 255;
	assert(rmx_sdb_complete(&io, &capacity, &r) == RMX_SDB_INVALID);
	p = start(&block);
	data[0] = 0x55;
	data[4095] = 0xa5;
	assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_OK);
	p[10] = 2; /* double-swapped DSL in older QEMU */
	assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_INVALID);
	p[10] = 0;
	p[11] = 2;
	assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_OK);
	p[11] = 0;
	for (i = 1; i < 256; ++i) {
		desc[8] = (u8)i;
		assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_INVALID);
	}
	desc[8] = 0;
	for (i = 0; i < 512; ++i) {
		p[i] ^= 0x80;
		assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_INVALID);
		p[i] ^= 0x80;
	}
	p[1] = 0x20;
	p[15] = 1;
	assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_INVALID);
	p[1] = 0;
	assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_INVALID);
	p[15] = 0;
	p[7] = 2;
	assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_CHECK);
	p[7] = 0;
	ucd[18]++;
	assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_INVALID);
	ucd[18]--;
	assert(rmx_sdb_complete(&io, &block, &r) == RMX_SDB_OK);
}

static void region_updates(void)
{
	struct rmx_sdb_cmd read = block;
	struct rmx_sdb_result result;
	const u32 bound = 4097, saved = lba;
	u8 *p;
	u32 a, b;

	lba = read.lba = 4096;
	p = start(&read);
	p[11] = 20; p[33] = 18; p[34] = 0x80; p[35] = 16; p[36] = 1;
	p[38] = 2; p[39] = 2; p[41] = 1; p[51] = 1;
	assert(rmx_sdb_complete(&io, &read, &result) == RMX_SDB_INVALID);
	assert(rmx_sdb_complete_lu(&io, &read, &result, lba) == RMX_SDB_INVALID);
	assert(rmx_sdb_complete_lu(&io, &read, &result, bound) == RMX_SDB_OK && result.hpb_update);
	for (a = 0; a < 256; a++) {
		for (b = 0; b < 256; b++) {
			p[38] = (u8)a;
			p[39] = (u8)b;
			bool valid = a <= 2 && b <= 2 && (a || b);
			assert(rmx_sdb_region_update(p + 34, 2, bound) == valid);
		}
	}
	p[38] = p[39] = 2;
	for (a = 0; a < 256; a++) {
		p[37] = (u8)a;
		assert((rmx_sdb_complete_lu(&io, &read, &result, bound) == RMX_SDB_OK) ==
		       (a == 0 || a == read.lun));
	}
	p[37] = 0;
	for (a = 0; a < 512; ++a) {
		p[a] ^= 0x80;
		assert(rmx_sdb_complete_lu(&io, &read, &result, bound) != RMX_SDB_OK);
		assert(!result.hpb_update);
		p[a] ^= 0x80;
	}
	static const u8 corrupt[][2] = {
		{ 1, 0x20 }, { 2, 1 }, { 3, 1 }, { 6, 1 }, { 7, 2 }, { 9, 2 }, { 11, 19 },
		{ 15, 1 }, { 33, 17 }, { 34, 0x70 }, { 35, 15 }, { 36, 0 }, { 36, 2 },
		{ 41, 2 }, { 43, 1 }, { 45, 2 }, { 47, 1 }, { 49, 2 }, { 51, 2 }
	};
	for (a = 0; a < sizeof(corrupt) / sizeof(corrupt[0]); a++) {
		u8 *field = p + corrupt[a][0], old = *field;
		*field = corrupt[a][1];
		assert(rmx_sdb_complete_lu(&io, &read, &result, bound) != RMX_SDB_OK);
		*field = old;
	}
	p[1] = 0x20; p[15] = 1;
	assert(rmx_sdb_complete_lu(&io, &read, &result, bound) == RMX_SDB_INVALID);
	p[1] = p[15] = 0;
	p[38] = 0; p[39] = 1;
	memset(p + 40, 0xff, 8); /* never interpret an uncounted slot */
	assert(rmx_sdb_complete_lu(&io, &read, &result, bound) == RMX_SDB_OK);
	p[38] = 1;
	assert(rmx_sdb_complete_lu(&io, &read, &result, bound) == RMX_SDB_INVALID);
	lba = saved;
	p = start(&capacity);
	p[11] = 20; p[33] = 18; p[34] = 0x80; p[35] = 16; p[36] = p[38] = 1;
	data[3] = 1; data[6] = 16;
	assert(rmx_sdb_complete_lu(&io, &capacity, &result, bound) == RMX_SDB_INVALID);
	puts("HPB notification bounds and all 65536 count pairs passed");
}

int main(void)
{
	invalid_areas();
	vectors();
	policies();
	responses();
	region_updates();
	printf("SDB command tests passed: SET_INIT=%d, %u flipped bits, %u byte pairs\n",
	       RMX_SDB_ALLOW_SET_INIT, corruptions, pairs);
	return 0;
}
