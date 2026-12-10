// SPDX-License-Identifier: GPL-2.0-only
/* RMX2121CN short USB diagnostic, MT6885 TOPRGU v2. The firmware owns
 * mode, timeout, reset routing and retained state. Only service an
 * already running timer. Do not install a restart or reset controller.
 */
#include <linux/bitfield.h>
#include <linux/crc32.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/watchdog.h>

#define RGU_MODE	0x000
#define RGU_LENGTH	0x004
#define RGU_RELOAD	0x008
#define RGU_STATUS	0x00c
#define RGU_COUNTER	0x514
#define RGU_ENABLED	BIT(0)
#define RGU_TICKS	GENMASK(15, 5)
#define RGU_PING	0x1971

struct rmx_rgu {
	void __iomem *base;
	struct watchdog_device wdd;
	spinlock_t lock;
	u32 reason, mode, length, status, initial, ticks;
	u32 pings, before, after;
};

static void rgu_record(const char *name, u32 value)
{
	char data[26];
	u32 crc;
	int i;

	scnprintf(data, sizeof(data), "%-16s:%08x", name, value);
	crc = crc32_le(~0U, (const u8 *)data, 25) ^ ~0U;
	for (i = 0; i < 31; i++)
		pr_info("RMXDEV1:%s:%08x:%02d%*s.\n", data, crc, i, i % 17, "");
}

static int rgu_ping(struct watchdog_device *wdd)
{
	struct rmx_rgu *r = watchdog_get_drvdata(wdd);
	unsigned long flags;
	u32 before, after, count;

	spin_lock_irqsave(&r->lock, flags);
	if (!(readl(r->base + RGU_MODE) & RGU_ENABLED) ||
	    FIELD_GET(RGU_TICKS, readl(r->base + RGU_LENGTH)) != r->ticks) {
		spin_unlock_irqrestore(&r->lock, flags);
		return -EIO;
	}
	before = readl(r->base + RGU_COUNTER);
	writel(RGU_PING, r->base + RGU_RELOAD);
	after = readl(r->base + RGU_COUNTER);
	r->before = before;
	r->after = after;
	count = ++r->pings;
	spin_unlock_irqrestore(&r->lock, flags);

	/* Bound pstore usage. Capture a second sample after the original
	 * disconnect window. The live count stays available in sysfs.
	 */
	if (count == 1 || count == 5 || count == 12)
		rgu_record("wd-pings", count);
	if (count == 5) {
		rgu_record("wd-before", before);
		rgu_record("wd-after", after);
	}
	return 0;
}

static const struct watchdog_info rgu_info = {
	.identity = "RMX2121 inherited TOPRGU",
	.options = WDIOF_KEEPALIVEPING,
};

static const struct watchdog_ops rgu_ops = {
	.owner = THIS_MODULE,
	.start = rgu_ping,
	.ping = rgu_ping,
};

/* Reading this attribute never pings the hardware. The counter is raw
 * because the OEM dump does not specify its encoding or latch latency.
 */
static ssize_t handoff_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct rmx_rgu *r = dev_get_drvdata(dev);
	unsigned long flags;
	u32 count, before, after, counter, mode, length;

	spin_lock_irqsave(&r->lock, flags);
	count = r->pings;
	before = r->before;
	after = r->after;
	counter = readl(r->base + RGU_COUNTER);
	mode = readl(r->base + RGU_MODE);
	length = readl(r->base + RGU_LENGTH);
	spin_unlock_irqrestore(&r->lock, flags);
	return sysfs_emit(buf,
		"reason=%u mode=%#x length=%#x status=%#x ticks=%u initial=%#x "
		"pings=%u before=%#x after=%#x counter=%#x live_mode=%#x live_length=%#x\n",
		r->reason, r->mode, r->length, r->status, r->ticks, r->initial,
		count, before, after, counter, mode, length);
}
static DEVICE_ATTR_RO(handoff);

static struct attribute *rgu_attrs[] = {
	&dev_attr_handoff.attr,
	NULL,
};
ATTRIBUTE_GROUPS(rgu);

static int rmx_rgu_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	struct rmx_rgu *r;
	int ret;

	if (!res || res->start != 0x10007000 || resource_size(res) != 0x1000)
		return -ENODEV;
	r = devm_kzalloc(dev, sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	if (of_property_read_u32(dev->of_node, "realme,boot-category", &r->reason) ||
	    r->reason > 6)
		return -EINVAL;
	r->base = devm_ioremap_resource(dev, res);
	if (IS_ERR(r->base))
		return PTR_ERR(r->base);
	spin_lock_init(&r->lock);
	platform_set_drvdata(pdev, r);
	r->mode = readl(r->base + RGU_MODE);
	r->length = readl(r->base + RGU_LENGTH);
	r->status = readl(r->base + RGU_STATUS);
	r->initial = readl(r->base + RGU_COUNTER);
	r->ticks = FIELD_GET(RGU_TICKS, r->length);

	if ((r->mode & RGU_ENABLED) && r->ticks >= 64) {
		/* One tick is 1/64 s. Round the reported seconds down. With
		 * WDOG_HW_RUNNING the core immediately pings and then uses
		 * half the smaller of timeout and max_hw_heartbeat_ms.
		 */
		r->wdd.parent = dev;
		r->wdd.info = &rgu_info;
		r->wdd.ops = &rgu_ops;
		r->wdd.timeout = r->ticks / 64;
		r->wdd.max_hw_heartbeat_ms = r->ticks * 1000 / 64;
		r->wdd.min_timeout = r->wdd.timeout;
		r->wdd.max_timeout = r->wdd.timeout;
		watchdog_set_drvdata(&r->wdd, r);
		watchdog_set_nowayout(&r->wdd, true);
		set_bit(WDOG_HW_RUNNING, &r->wdd.status);
		ret = devm_watchdog_register_device(dev, &r->wdd);
		if (ret)
			return dev_err_probe(dev, ret, "inherited watchdog registration failed\n");
	} else {
		dev_info(dev, "inactive or short timer, observing only\n");
	}
	rgu_record("wd-reason", r->reason);
	rgu_record("wd-mode", r->mode);
	rgu_record("wd-length", r->length);
	rgu_record("wd-status", r->status);
	rgu_record("wd-initial", r->initial);
	return 0;
}

static const struct of_device_id rgu_match[] = {
	{ .compatible = "realme,rmx2121-inherited-toprgu" },
	{}
};

static struct platform_driver rgu_driver = {
	.probe = rmx_rgu_probe,
	.driver = {
		.name = "rmx-inherited-toprgu",
		.of_match_table = rgu_match,
		.dev_groups = rgu_groups,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(rgu_driver);
