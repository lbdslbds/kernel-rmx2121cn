// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include "media-policy.h"

int main(void)
{
	unsigned int n = 0;

	for (unsigned int op = 0; op < 256; op++) {
		bool read = op == 0 || op == 3 || op == 8 || op == 18 || op == 26 ||
			    op == 37 || op == 40 || op == 77 || op == 90 ||
			    op == 136 || op == 160 || op == 168;
		for (unsigned int arg = 0; arg < 256; arg++) {
			assert(!rmx_ufs_scsi_allowed(op, arg, true));
			assert(rmx_ufs_scsi_allowed(op, arg, false) ==
			       (read || (op == 158 && arg == 16)));
			assert(!rmx_ufs_query_allowed(1, op, arg, 0, 0, true));
			assert(rmx_ufs_query_allowed(1, op, arg, 0, 0, false) ==
			       (op == 1 || op == 3 || op == 5));
			assert(!rmx_ufs_query_allowed(129, op, arg, 0, 0, true));
			assert(rmx_ufs_query_allowed(129, op, arg, 0, 0, false) ==
			       (op == 6 && arg == 1));
			assert(!rmx_ufs_query_allowed(129, op, arg, 1, 0, false));
			assert(!rmx_ufs_query_allowed(129, op, arg, 0, 1, false));
			assert(!rmx_ufs_query_allowed(0, op, arg, 0, 0, false));
			n++;
		}
	}
	printf("UFS policy: %u opcode/argument combinations checked\n", n);
	return 0;
}
