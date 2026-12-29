/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Short cabled MT6885 diagnostic, included only by the opt-in kernel.
 * No block/SCSI registration, HCE toggle, reset, SMC or management commands.
 * Full lifetime ownership of the device reference, MMIO and DMA allocation.
 * A reset from the physical buttons ends this one-shot session.
 */
#include <crypto/sha2.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/initrd.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/uidgid.h>
#include "sdb-engine.h"

#if IS_ENABLED(CONFIG_BLOCK) || IS_ENABLED(CONFIG_SCSI) || IS_ENABLED(CONFIG_SCSI_UFSHCD) || \
	IS_ENABLED(CONFIG_MODULES) || IS_ENABLED(CONFIG_DEVMEM) || IS_ENABLED(CONFIG_IOMMU_SUPPORT)
#error Require the isolated minimal board diagnostic
#endif

struct rmx_sdb_board {
	struct rmx_reader r;
	struct platform_device *pdev;
	void __iomem *hci, *infra, *top, *pll;
	u8 token[16], nonce[16], hashes[RMX_SDB_PAGES][2][32], scratch[4096];
	u32 site;
	bool forbidden_write;
};

static struct rmx_sdb_board rmx_board;
static DEFINE_MUTEX(rmx_sdb_lock);

static u32 rmx_host_load(void *ctx, u32 reg)
{
	struct rmx_sdb_board *b = ctx;

	switch (reg) {
	case RMX_CAP: case RMX_VER: case RMX_AH: case RMX_IS: case RMX_IE: case RMX_CS:
	case RMX_CE: case RMX_AG: case RMX_TRL: case RMX_TRH: case RMX_TDB: case RMX_TRS:
	case RMX_TML: case RMX_TMH: case RMX_MDB: case RMX_MRS: case RMX_REFCLK:
		return b->forbidden_write ? ~0U : readl(b->hci + reg);
	default:
		return ~0U;
	}
}

static void rmx_host_store(void *ctx, u32 reg, u32 val)
{
	struct rmx_sdb_board *b = ctx;
	struct rmx_reader *r = &b->r;
	bool permit = false;

	switch (reg) {
	case RMX_IE:
		permit = !val && r->step == RMX_SURVEYED;
		break;
	case RMX_IS:
		permit = r->step == RMX_SURVEYED ?
			(!(val & ~0x711U) && val == r->entry.is) : (val == 1 && r->dma_owned);
		break;
	case RMX_TRL: case RMX_TRH: case RMX_TML: case RMX_TMH:
		permit = r->step == RMX_SURVEYED && r->lists_stopped &&
			 !readl(b->hci + RMX_TRS) && !readl(b->hci + RMX_MRS) &&
			 !readl(b->hci + RMX_TDB) && !readl(b->hci + RMX_MDB) &&
			 val == (reg == RMX_TRL ? r->tr_dma : reg == RMX_TML ? r->tm_dma : 0);
		break;
	case RMX_TRS: case RMX_MRS:
		permit = (val == 0 || (val == 1 && r->step == RMX_SURVEYED && rmx_bases(r))) &&
			 !readl(b->hci + RMX_TDB) && !readl(b->hci + RMX_MDB);
		break;
	case RMX_TDB:
		permit = val == 1 && r->dma_owned && !r->lists_stopped &&
			 r->issued == r->answered + 1 && rmx_idle_io(r) && rmx_bases(r);
		break;
	}
	/* Recheck here too. The caller may have been preempted between its
	 * validation and this final store. Do not try to clear a busy slot.
	 */
	if (permit && (reg == RMX_IE || reg == RMX_IS)) {
		u32 ie = reg == RMX_IE ? r->entry.ie : 0;
		u32 pending = reg == RMX_IE ? r->entry.is : val;

		permit = !readl(b->hci + RMX_TDB) && !readl(b->hci + RMX_MDB) &&
			 readl(b->hci + RMX_TRS) == 1 && readl(b->hci + RMX_MRS) == 1 &&
			 readl(b->hci + RMX_CE) == 1 && readl(b->hci + RMX_CS) == r->entry.hcs &&
			 readl(b->hci + RMX_AG) == r->entry.ag && !readl(b->hci + RMX_AH) &&
			 readl(b->hci + RMX_REFCLK) == 3 &&
			 readl(b->hci + RMX_IE) == ie && readl(b->hci + RMX_IS) == pending;
	} else if (permit) {
		u32 tr = readl(b->hci + RMX_TRS), tm = readl(b->hci + RMX_MRS);
		u32 before_tr = reg == RMX_TDB || (reg == RMX_TRS && !val);
		u32 before_tm = reg == RMX_TDB || reg == RMX_TRS || (reg == RMX_MRS && !val);

		permit = tr == before_tr && tm == before_tm &&
			 readl(b->hci + RMX_CS) == r->entry.hcs &&
			 readl(b->hci + RMX_AG) == r->entry.ag && !readl(b->hci + RMX_AH) &&
			 readl(b->hci + RMX_REFCLK) == 3 && rmx_idle_io(r);
	}
	if (b->forbidden_write || !permit) {
		b->forbidden_write = true;
		return;
	}
	writel(val, b->hci + reg);
}

static bool rmx_host_power(void *ctx)
{
	struct rmx_sdb_board *b = ctx;

	return !b->forbidden_write && !(readl(b->infra + 0xac) & 0x70003800U) &&
	       !(readl(b->infra + 0xc8) & BIT(5)) &&
	       ((readl(b->top + 0xd0) >> 16) & 0x87) == 6 &&
	       (readl(b->pll + 0x350) & 1) && (readl(b->pll + 0x35c) & 3) == 1;
}

static void rmx_host_wait(void *ctx, u32 us)
{
	usleep_range(us, us + 30);
}

static void rmx_host_barrier(void *ctx, bool submit)
{
	if (submit)
		dma_wmb();
	else
		dma_rmb();
}

static bool rmx_host_digest(void *ctx, u32 i, u32 lba, const u8 *data)
{
	struct rmx_sdb_board *b = ctx;
	struct sha256_ctx hash;
	u8 bytes[4];
	unsigned int j;

	if (i >= RMX_SDB_PAGES || b->r.plan.lba[i] != lba)
		return false;
	/* Do not pass a possibly non-cacheable DMA mapping to SIMD code. */
	for (j = 0; j < sizeof(b->scratch); j++)
		b->scratch[j] = READ_ONCE(data[j]);
	bytes[0] = lba >> 24;
	bytes[1] = lba >> 16;
	bytes[2] = lba >> 8;
	bytes[3] = lba;
	sha256(b->scratch, sizeof(b->scratch), b->hashes[i][0]);
	sha256_init(&hash);
	sha256_update(&hash, b->nonce, sizeof(b->nonce));
	sha256_update(&hash, bytes, sizeof(bytes));
	sha256_update(&hash, b->scratch, sizeof(b->scratch));
	sha256_final(&hash, b->hashes[i][1]);
	memzero_explicit(b->scratch, sizeof(b->scratch));
	return true;
}

/* The original node's unavailable OEM clock providers must not be replaced
 * with another SoC's bindings. Use its unbound, OF-populated platform device
 * under the device lock. Do the OF DMA configuration normally done by probe.
 */
static enum rmx_err rmx_prepare_host(struct rmx_sdb_board *b, struct device *dev)
{
	struct rmx_reader *r = &b->r;
	struct resource *res;
	dma_addr_t bus = 0;
	u8 *mem;
	unsigned int i;

	b->site = 1;
	if (dev->driver || !dev->of_node || !of_device_is_available(dev->of_node) ||
	    !of_device_is_compatible(dev->of_node, "mediatek,ufshci") ||
	    dev->dma_range_map || of_property_present(dev->of_node, "iommus") ||
	    of_property_present(dev->of_node, "dma-ranges") ||
	    of_property_present(dev->of_node, "memory-region") ||
	    of_property_present(dev->of_node->parent, "dma-ranges") ||
	    of_property_present(dev->of_node->parent, "iommus"))
		return RMX_PLATFORM;
	b->site = 2;
	res = platform_get_resource(b->pdev, IORESOURCE_MEM, 0);
	if (!res || res->start != 0x11270000 || resource_size(res) != 0x2300 ||
	    !request_mem_region(res->start, resource_size(res), "rmx-ufs-sdb"))
		return RMX_PLATFORM;
	b->site = 3;
	b->infra = ioremap(0x10001000, SZ_4K);
	b->top = ioremap(0x10000000, SZ_4K);
	b->pll = ioremap(0x1000c000, 0xe00);
	b->hci = ioremap(res->start, SZ_4K);
	if (!b->infra || !b->top || !b->pll || !b->hci)
		return RMX_PLATFORM;
	b->site = 4;
	if (of_dma_configure(dev, dev->of_node, true) || dev->dma_range_map ||
	    dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32)) ||
	    !dev->dma_mask || *dev->dma_mask != DMA_BIT_MASK(32) ||
	    dev->coherent_dma_mask != DMA_BIT_MASK(32))
		return RMX_MEMORY;
	b->site = 5;
	mem = dma_alloc_coherent(dev, 4 * SZ_4K, &bus, GFP_KERNEL);
	if (!mem || bus > 0xffffc000ULL || bus < 0x40000000ULL ||
	    !IS_ALIGNED(bus, SZ_4K) || !IS_ALIGNED((unsigned long)mem, SZ_4K))
		return RMX_MEMORY;
	for (i = 0; i < 4 * SZ_4K; ++i)
		WRITE_ONCE(mem[i], 0);
	r->tr_dma = bus;
	r->tasks = mem + SZ_4K;
	r->tm_dma = bus + SZ_4K;
	r->io = (struct rmx_sdb_io) {
		.utrd = mem, .ucd = mem + 2 * SZ_4K, .data = mem + 3 * SZ_4K,
		.ucd_dma = bus + 2 * SZ_4K, .data_dma = bus + 3 * SZ_4K,
		.read_allowed = rmx_next_page, .policy = r,
	};
	r->hw = (struct rmx_sdb_hw) {
		.ctx = b, .rd = rmx_host_load, .wr = rmx_host_store, .pause_us = rmx_host_wait,
		.powered = rmx_host_power, .barrier_io = rmx_host_barrier, .digest = rmx_host_digest,
	};
	b->site = 6;
	return rmx_memory_ok(r) ? RMX_SUCCESS : RMX_MEMORY;
}

/* Read this single private file once, before PID 1. Missing or invalid file
 * leaves only a diagnostic status. No host-supplied LBAs or capacities over sysfs.
 */
static bool __init rmx_get_plan(struct rmx_sdb_board *b)
{
	struct rmx_sdb_plan *p = &b->r.plan;
	u8 raw[RMX_SDB_PLAN_BYTES + 1];
	struct file *file;
	loff_t pos = 0;
	ssize_t n;
	unsigned int i;

	wait_for_initramfs();
	file = filp_open("/ufs.plan", O_RDONLY | O_NOFOLLOW, 0);
	if (IS_ERR(file))
		return false;
	if (!S_ISREG(file_inode(file)->i_mode) || (file_inode(file)->i_mode & 07777) != 0400 ||
	    !uid_eq(file_inode(file)->i_uid, GLOBAL_ROOT_UID) ||
	    i_size_read(file_inode(file)) != RMX_SDB_PLAN_BYTES) {
		filp_close(file, NULL);
		return false;
	}
	n = kernel_read(file, raw, sizeof(raw), &pos);
	filp_close(file, NULL);
	if (n != RMX_SDB_PLAN_BYTES || memcmp(raw, "RMXPLAN1", 8) ||
	    rmx_sdb_zero(raw + 8, 16) ||
	    (crc32_le(~0U, raw, n - 4) ^ ~0U) != rmx_sdb_be32(raw + n - 4))
		return false;
	memcpy(b->token, raw + 8, 16);
	for (i = 0; i < 3; i++)
		p->blocks[i] = rmx_sdb_be32(raw + 24 + i * 4);
	for (i = 0; i < RMX_SDB_PAGES; i++)
		p->lba[i] = rmx_sdb_be32(raw + 36 + i * 4);
	memzero_explicit(raw, sizeof(raw));
	return rmx_plan_valid(p);
}

static ssize_t rmx_sdb_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct rmx_sdb_board *b = &rmx_board;
	struct rmx_reader *r = &b->r;
	struct rmx_sdb_snapshot *s = &r->last;
	unsigned int i;
	int len;

	mutex_lock(&rmx_sdb_lock);
	len = sysfs_emit(buf, "RMXSDB1 step=%u error=%u site=%u owned=%u stopped=%u veto=%u "
			 "issued=%u answered=%u reads=%u pages=%u writes=%u op=%u lun=%u "
			 "ocs=%x response=%x residual=%x segment=%x sense=%x asc=%x ascq=%x "
			 "meta=%x flags=%x slen=%x "
			 "hce=%x hcs=%x ref=%x ahit=%x ie=%x is=%x ag=%x "
			 "tr=%x tm=%x trs=%x tms=%x c0=%u c1=%u c2=%u "
			 "hpb=%x hint=%x counts=%x\n",
			 r->step, r->error, b->site, r->dma_owned, r->lists_stopped, b->forbidden_write,
			 r->issued, r->answered, r->reads, r->pages, r->writes, r->last_cmd.op, r->last_cmd.lun,
			 r->ocs, r->response, r->residual, r->segment,
			 r->result.sense_key, r->result.asc, r->result.ascq,
			 r->reply_meta, r->reply_flags, r->reply_sense,
			 s->hce, s->hcs, s->ref, s->ahit, s->ie, s->is, s->ag,
			 s->tr, s->tm, s->tr_run, s->tm_run, r->capacity[0], r->capacity[1], r->capacity[2],
			 r->hpb_pages, r->hint_header, r->hint_counts);
	for (i = 0; i < r->pages; ++i)
		len += sysfs_emit_at(buf, len, "%08x %*phN %*phN\n", r->plan.lba[i],
				     32, b->hashes[i][0], 32, b->hashes[i][1]);
	mutex_unlock(&rmx_sdb_lock);
	return len;
}

static ssize_t rmx_sdb_step_store(struct kobject *kobj, struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	struct rmx_sdb_board *b = &rmx_board;
	struct rmx_reader *r = &b->r;
	enum rmx_step target;
	u8 token[16], nonce[16];
	struct device *dev;
	int ret = -EINVAL;

	if (count != 67 || buf[0] < '2' || buf[0] > '9' || buf[1] != ' ' || buf[34] != ' ' ||
	    hex2bin(token, buf + 2, sizeof(token)) || hex2bin(nonce, buf + 35, sizeof(nonce)) ||
	    memcmp(token, b->token, sizeof(token)) || rmx_sdb_zero(nonce, sizeof(nonce)))
		return -EINVAL;
	target = buf[0] - '0';
	mutex_lock(&rmx_sdb_lock);
	if (!rmx_step_allowed(r, target) || !b->pdev)
		goto out;
	if (target == RMX_SURVEYED)
		memcpy(b->nonce, nonce, sizeof(nonce));
	else if (memcmp(b->nonce, nonce, sizeof(nonce)))
		goto out;
	dev = &b->pdev->dev;
	device_lock(dev);
	if (dev->driver)
		r->error = RMX_PLATFORM;
	else if (target == RMX_SURVEYED)
		r->error = rmx_prepare_host(b, dev);
	if (r->error || b->forbidden_write)
		r->step = RMX_FAILED;
	else
		rmx_advance(r, target);
	device_unlock(dev);
	pr_info("RMX_SDB stage=%u result=%u error=%u answered=%u reads=%u\n",
		target, r->step, r->error, r->answered, r->reads);
	ret = r->step == target && !b->forbidden_write ? (int)count : -EIO;
out:
	mutex_unlock(&rmx_sdb_lock);
	memzero_explicit(token, sizeof(token));
	return ret;
}

static struct kobj_attribute rmx_sdb_status_attr = __ATTR_RO(rmx_sdb);
static struct kobj_attribute rmx_sdb_step_attr = __ATTR_WO(rmx_sdb_step);

static int __init rmx_sdb_install(void)
{
	struct rmx_sdb_board *b = &rmx_board;
	struct rmx_reader *r = &b->r;
	const u32 *v = rmx_hci_boot.values;
	struct device_node *np;
	int ret;

	BUILD_BUG_ON(PAGE_SIZE != SZ_4K);
	BUILD_BUG_ON(RMX_SDB_PAGES * 139 + 768 > PAGE_SIZE);
	r->error = RMX_BOOT;
	if (rmx_ufs_fdt_ok && rmx_mtu3_allowed && rmx_hci_boot.state == RMX_HCI_SAMPLED &&
	    rmx_hci_boot.supply == 7 && v[RMX_HCI_VER] == 0x200 && v[RMX_HCI_HCE] == 1 &&
	    (v[RMX_HCI_HCS] & 63) == 15 && v[RMX_HCI_REF] == 3 &&
	    !v[RMX_HCI_TR_DB] && !v[RMX_HCI_TM_DB] && v[RMX_HCI_TR_RS] == 1 &&
	    v[RMX_HCI_TM_RS] == 1) {
		r->boot.cap = v[RMX_HCI_CAP];
		r->boot.ver = v[RMX_HCI_VER];
		r->error = RMX_PLAN;
		if (rmx_get_plan(b)) {
			np = of_find_node_by_path("/ufshci@11270000");
			if (np)
				b->pdev = of_find_device_by_node(np);
			of_node_put(np);
			r->error = b->pdev ? RMX_SUCCESS : RMX_PLATFORM;
		}
	}
	r->step = r->error ? RMX_FAILED : RMX_ARMED;
	ret = sysfs_create_file(kernel_kobj, &rmx_sdb_status_attr.attr);
	if (ret || r->error)
		return ret;
	ret = sysfs_create_file(kernel_kobj, &rmx_sdb_step_attr.attr);
	if (!ret)
		ret = sysfs_file_change_owner(kernel_kobj, "rmx_sdb_step", KUIDT_INIT(2000), KGIDT_INIT(2000));
	return ret;
}
late_initcall(rmx_sdb_install);
