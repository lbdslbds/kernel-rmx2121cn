/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_RO_POLICY_H
#define RMX_RO_POLICY_H
/* The only supported layout has two LP slots with two copies, each fitting
 * in the first page of its 64 KiB slot. Units here are 4 KiB, never sectors.
 * The values come from the private root helper, never the USB command text.
 */
struct rmx_ro_range {
	u32 blocks, super, span, offset, count;
};

enum rmx_ro_kind { RO_DENY, RO_IDENTIFY, RO_GPT, RO_LP, RO_SYSTEM };

static inline bool rmx_range_valid(const struct rmx_ro_range *r)
{
	return r->blocks >= 2048 && r->blocks < 0x80000000U &&
	       r->super >= 34 && r->super < r->blocks - 8 &&
	       r->span <= r->blocks - 8 - r->super &&
	       r->offset >= 67 && r->offset < r->span &&
	       r->count && r->count <= r->span - r->offset;
}

static inline bool rmx_contains(u32 base, u32 length, u32 lba, u32 nr)
{
	return nr && lba >= base && nr <= length && lba - base <= length - nr;
}

static inline u32 rmx_read_be32(const u8 *p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

/* A transfer can never cross a range boundary. Direction: 0 = no data,
 * 1 = device to host. The SG mapper may pad the PRDT, not the CDB length.
 */
static inline enum rmx_ro_kind
rmx_classify(const struct rmx_ro_range *r, u32 stage, u64 lun, const u8 *c,
	     u32 len, u32 dir, u32 bytes)
{
	u32 lba, nr;

	if (!r || !c || !rmx_range_valid(r) || stage < 3 || stage > 5 ||
	    lun != 2 || dir > 1 || dir != !!bytes || bytes > 131072 || len < 6 || len > 16)
		return RO_DENY;
	switch (c[0]) {
	case 0x00: /* TEST UNIT READY */
		return len == 6 && !bytes ? RO_IDENTIFY : RO_DENY;
	case 0x03: /* REQUEST SENSE */
	case 0x12: /* INQUIRY */
		return len == 6 && bytes && bytes <= 4096 ? RO_IDENTIFY : RO_DENY;
	case 0x25: /* READ CAPACITY(10) */
		return len == 10 && bytes == 8 ? RO_IDENTIFY : RO_DENY;
	case 0x5a: /* MODE SENSE(10) */
		return len == 10 && bytes && bytes <= 4096 ? RO_IDENTIFY : RO_DENY;
	case 0x9e: /* SERVICE ACTION IN: READ CAPACITY(16) only */
		return len == 16 && c[1] == 0x10 && bytes == 32 ? RO_IDENTIFY : RO_DENY;
	case 0x28:
		if (len != 10 || (c[1] & ~0x18U))
			return RO_DENY;
		lba = rmx_read_be32(c + 2);
		nr = ((u32)c[7] << 8) | c[8];
		break;
	case 0x88:
		if (len != 16 || (c[1] & ~0x18U) || rmx_read_be32(c + 2))
			return RO_DENY;
		lba = rmx_read_be32(c + 6);
		nr = rmx_read_be32(c + 10);
		break;
	default:
		return RO_DENY;
	}
	if (!nr || nr > 32 || nr * 4096 != bytes)
		return RO_DENY;
	if (rmx_contains(0, 6, lba, nr) || rmx_contains(r->blocks - 8, 8, lba, nr))
		return RO_GPT;
	if (stage >= 4 && nr == 1 && lba >= r->super) {
		u32 off = lba - r->super;

		if (off == 1 || off == 2 || off == 3 || off == 19 || off == 35 || off == 51)
			return RO_LP;
	}
	if (stage == 5 && rmx_contains(r->super + r->offset, r->count, lba, nr))
		return RO_SYSTEM;
	return RO_DENY;
}

static inline bool rmx_bus_span(u64 start, u32 size)
{
	return start >= 0x40000000ULL && start <= 0xffffffffULL &&
	       size && !(start & 3) && !(size & 3) && size <= 0x100000000ULL - start;
}
#endif
