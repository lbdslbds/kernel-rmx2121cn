// SPDX-License-Identifier: GPL-2.0-only
/* No phone or controller. Use the unmodified pre- and post-probe code. */
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <assert.h>
#include <string.h>
#include <sys/types.h>
typedef uint32_t u32;
typedef uint16_t u16;
#define __init
#define __iomem
#define __initdata
#define __ro_after_init
#define ARRAY_SIZE(v) (sizeof(v) / sizeof(*v))
#define RMX_PWRAP_DEW_READ_TEST 0x40e
#define RMX_PWRAP_DEW_TEST_VALUE 0x5aa5
#define sysfs_emit(p, ...) snprintf((p), 4096, __VA_ARGS__)
#include "boot-port.h"
#include <linux/mfd/mt6359p/registers.h>
struct kobject {
	int x;
};
struct kobj_attribute {
	int x;
};
#include "snapshot.h"
static bool rmx_mtu3_allowed, rmx_ufs_fdt_ok;
static u32 rmx_origin_code, clear_reads, nth_error, bad_reg, reads, cable, slept, mac_reads;
static u32 ippc[64], mac[0x2500 / 4];

static int rmx_pmic_read(void *base, u16 address, u16 *out)
{
	assert(base == (void *)ippc);
	if (++reads == nth_error)
		return -EIO;
	switch (address) {
	case 0xa88:
		*out = reads <= clear_reads ? 0 : cable;
		break;
	case 0x40e:
		*out = 0x5aa5;
		break;
	case MT6359P_DA_VUSB_B_EN_ADDR:
	case MT6359P_DA_VA09_B_EN_ADDR:
		*out = 1;
		break;
	default:
		assert(false);
	}
	if (address == bad_reg)
		*out = 0xffff;
	return 0;
}

static void msleep(u32 n)
{
	assert(n == 40);
	slept++;
}

static u32 readl(void *p)
{
	if ((uintptr_t)p - (uintptr_t)mac < sizeof(mac)) {
		assert(p == mac + 0xc10 / 4 || p == mac + 0x2404 / 4);
		mac_reads++;
	} else
		assert((uintptr_t)p - (uintptr_t)ippc < sizeof(ippc));
	return *(u32 *)p;
}

static void rmx_port_note(const char *name, u32 v)
{
	assert(strlen(name) <= 16 && v <= 5);
}

#include "admission.h"
static struct rmx_snapshot sample;

static void reset(void)
{
	sample = (struct rmx_snapshot){ .id = 0x20180724,
					.sub = 0x10010000,
					.cap = 0x101,
					.reset = 0x10411021,
					.dev = 1,
					.u2 = 0x4f,
					.acr1 = 0xa44400,
					.acr5 = 0x40801000,
					.acr6 = 0x900442,
					.dtm0 = 0x2000000,
					.phya1 = 0x60000007 };
	rmx_port_path = rmx_port_reads = rmx_port_ready = 0;
	rmx_port_sts1 = rmx_port_sts2 = rmx_port_u2 = rmx_port_otg = rmx_port_epinfo =
	    rmx_port_power = 0;
	rmx_port_reset_seen = rmx_mtu3_allowed = false;
	rmx_ufs_fdt_ok = true;
	clear_reads = nth_error = bad_reg = reads = slept = mac_reads = 0;
	cable = 1;
	memset(ippc, 0, sizeof(ippc));
	memset(mac, 0, sizeof(mac));
	ippc[0] = 0x10411020;
	ippc[0x10 / 4] = 0x501;
	ippc[0x14 / 4] = 1;
	ippc[0x50 / 4] = 0x48;
	mac[0xc10 / 4] = 0x808;
}

static void admit(void)
{
	rmx_port_observe(&sample);
	rmx_port_admit(ippc, 0x5930);
}

static void denied(void)
{
	assert(!rmx_mtu3_allowed && !rmx_port_ready && !rmx_port_path && !mac_reads);
	assert(rmx_port_check(ippc, mac) == -ENODEV && !mac_reads);
}

static void line(void)
{
	char buf[4096] = { 0 };
	assert(rmx_port_show(NULL, NULL, buf) > 0);
	fputs(buf, stdout);
}

int main(void)
{
	for (u32 i = 0; i <= 124; i++) {
		reset();
		clear_reads = i;
		admit();
		assert(rmx_mtu3_allowed && rmx_port_path == 2 && slept == i + 1 && reads == i + 5 &&
		       !mac_reads);
		assert(!rmx_port_check(ippc, mac) && rmx_port_ready && mac_reads == 2);
		assert(rmx_port_check(ippc, mac) == -ENODEV && mac_reads == 2);
		line();
	}
	reset();
	rmx_mtu3_allowed = true;
	rmx_port_admit(ippc, 0x5930);
	assert(rmx_port_path == 1 && !reads && !rmx_port_check(ippc, mac) && !mac_reads);
	line();
	reset();
	clear_reads = 125;
	admit();
	denied();
	reset();
	cable = 0;
	admit();
	denied();
	reset();
	sample.dev = 0;
	admit();
	denied();
	assert(!reads);
	reset();
	rmx_ufs_fdt_ok = false;
	admit();
	denied();
	assert(!reads);
	for (u32 i = 1; i <= 5; i++) {
		reset();
		nth_error = i;
		admit();
		denied();
	}
	u32 bad[] = { 0xa88, 0x40e, MT6359P_DA_VA09_B_EN_ADDR, MT6359P_DA_VUSB_B_EN_ADDR };
	for (u32 i = 0; i < 4; i++) {
		reset();
		bad_reg = bad[i];
		admit();
		denied();
	}
	u32 ctrl[] = { 0, 8, 0x98, 0x50, 0x10, 0x14 };
	for (u32 i = 0; i < 6; i++) {
		reset();
		admit();
		ippc[ctrl[i] / 4] ^= 1;
		assert(rmx_port_check(ippc, mac) == -ENODEV && !mac_reads && !rmx_port_ready);
	}
	for (u32 i = 0; i < 2; i++) {
		reset();
		admit();
		mac[i ? 0x2404 / 4 : 0xc10 / 4] ^= 0x40;
		assert(rmx_port_check(ippc, mac) == -ENODEV && mac_reads == 2 && !rmx_port_ready);
	}
	return 0;
}
