/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared by the lab's two submission checks and the standalone test. */
static inline bool rmx_ufs_scsi_allowed(unsigned int op, unsigned int byte1,
					bool outbound)
{
	if (outbound)
		return false;
	switch (op) {
	case 0x00: /* TEST UNIT READY */
	case 0x03: /* REQUEST SENSE */
	case 0x08: /* READ(6) */
	case 0x12: /* INQUIRY */
	case 0x1a: /* MODE SENSE(6) */
	case 0x25: /* READ CAPACITY(10) */
	case 0x28: /* READ(10) */
	case 0x4d: /* LOG SENSE */
	case 0x5a: /* MODE SENSE(10) */
	case 0x88: /* READ(16) */
	case 0xa0: /* REPORT LUNS */
	case 0xa8: /* READ(12) */
		return true;
	case 0x9e: /* SERVICE ACTION IN(16), READ CAPACITY(16) only */
		return byte1 == 0x10;
	default:
		return false;
	}
}

static inline bool rmx_ufs_query_allowed(unsigned int function, unsigned int op,
					 unsigned int idn, unsigned int index,
					 unsigned int selector, bool payload)
{
	if (payload)
		return false;
	if (function == 0x01)
		return op == 1 || op == 3 || op == 5;
	/* Link initialization needs SET_FLAG(fDeviceInit), never WRITE_ATTR. */
	return function == 0x81 && op == 6 && idn == 1 && !index && !selector;
}
