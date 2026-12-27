/* Host shim for the same libfdt adaptor that is included in ARM64 setup.c. */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RMX_USB_DEVICE 1
static bool rmx_usb_handoff_matches, rmx_usb_port_matches;
typedef uint32_t u32;
typedef uint8_t u8;
typedef uint64_t u64;
typedef uint64_t phys_addr_t;
#define __init
#define __initdata
#define __initconst
#define __aligned(n) __attribute__((aligned(n)))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define pr_info(...) printf(__VA_ARGS__)
#include "fdt-measured-layout.h"

static int reason_test(void)
{
#define CASE(s, n) do { if (rmx_boot_category(s, sizeof(s)) != (n)) return 1; } while (0)
	CASE("androidboot.bootreason=reboot", 1);
	CASE("  private=value\tandroidboot.bootreason=Watchdog  ", 2);
	CASE("androidboot.bootreason=wdt foo=bar", 2);
	CASE("androidboot.bootreason=kernel_panic", 3);
	CASE("androidboot.bootreason=usb", 5);
	CASE("xandroidboot.bootreason=wdt", 0);
	CASE("androidboot.bootreason=wdt-extra", 0);
	CASE("androidboot.bootreason=reboot androidboot.bootreason=wdt", 0);
	CASE("androidboot.bootreason=wdt\0secret", 0);
	CASE(" \t ", 0);
	CASE("", 0);
#undef CASE
	return rmx_boot_category(NULL, 0) || rmx_boot_category("androidboot.bootreason=wdt", 7);
}

int main(int argc, char **argv)
{
	unsigned char bin[SZ_512K];
	FILE *fd;
	size_t size;
	int result;

	if (reason_test())
		return 6;
	if (argc == 2 && !strcmp(argv[1], "--self-test"))
		return 0;
	if (argc != 3 || !(fd = fopen(argv[1], "rb")))
		return 1;
	size = fread(bin, 1, sizeof(bin), fd);
	fclose(fd);
	if (size < sizeof(struct fdt_header) || size >= sizeof(bin) ||
	    fdt_totalsize(bin) != size || fdt_check_header(bin))
		return 2;
#ifdef RMX_UFS_OBSERVE
	if (!strcmp(argv[2], "--match-ufs-only"))
		return rmx_ufs_match_handoff(bin) ? 0 : 7;
#endif
	result = rmx_prepare_boot_fdt(bin, RMX_LAYOUT_FDT_PHYS);
	if (result || !rmx_usb_handoff_matches || !rmx_usb_port_matches) {
		fprintf(stderr, "rmx_prepare_boot_fdt: %d\n", result);
		return 3;
	}
#ifdef RMX_UFS_OBSERVE
	if (!rmx_ufs_fdt_ok) {
		fprintf(stderr, "UFS observation disabled due to hardware mismatch\n");
		return 7;
	}
#endif
	if (rmx_validate_fdt(bin, RMX_LAYOUT_FDT_PHYS) ||
	    !rmx_validate_fdt(bin, RMX_LAYOUT_FDT_PHYS + 8) ||
	    !rmx_validate_fdt(rmx_tree_buffer, RMX_LAYOUT_FDT_PHYS))
		return 4;
	fd = fopen(argv[2], "wb");
	size = fdt_totalsize(rmx_tree_buffer);
	if (!fd || fwrite(rmx_tree_buffer, 1, size, fd) != size || fclose(fd))
		return 5;
	return 0;
}
