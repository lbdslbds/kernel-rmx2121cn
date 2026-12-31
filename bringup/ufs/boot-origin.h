/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_BOOT_ORIGIN_H
#define RMX_BOOT_ORIGIN_H
/*
 * Observe a single exact bootloader token from the already validated FDT.
 * Keep only a small enum. Do not copy, print or execute the original command
 * line. This is evidence only: it cannot grant permission for hardware I/O.
 */
static inline unsigned int rmx_origin_parse(const char *args, int len)
{
	static const char key[] = "androidboot.bootreason=";
	unsigned int origin = 0;
	int i = 0, start, n;
	bool seen = false;

	if (!args || len < 2 || len > 4096 || args[len - 1] ||
	    memchr(args, 0, len - 1))
		return 0;
	while (i < len - 1) {
		bool quoted = false;

		while (i < len - 1 && (args[i] == ' ' || args[i] == '\t'))
			i++;
		start = i;
		while (i < len - 1) {
			if (!quoted && (args[i] == ' ' || args[i] == '\t'))
				break;
			if (args[i] == '"')
				quoted = !quoted;
			if ((unsigned char)args[i] < 32 || (unsigned char)args[i] > 126)
				return 0;
			i++;
		}
		if (quoted)
			return 0;
		n = i - start;
		if (n < (int)sizeof(key) - 1 || memcmp(args + start, key, sizeof(key) - 1))
			continue;
		if (seen)
			return 0;
		seen = true;
		start += sizeof(key) - 1;
		n = i - start;
		if (n == 8 && !memcmp(args + start, "PowerKey", 8))
			origin = 1;
		else if (n == 6 && !memcmp(args + start, "reboot", 6))
			origin = 2;
		else if (n == 3 && !memcmp(args + start, "rtc", 3))
			origin = 3;
		else if (n == 3 && !memcmp(args + start, "usb", 3))
			origin = 4;
		else if (n == 7 && !memcmp(args + start, "charger", 7))
			origin = 5;
	}
	return origin;
}
#endif
