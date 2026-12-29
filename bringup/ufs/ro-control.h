/* SPDX-License-Identifier: GPL-2.0-only */
/* Process context only. No command line parameter, auto-probe scan, raw
 * output, CDB input or register access from the status reader.
 */
static ssize_t rmx_ro_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	/* Leave status readable if discovery is waiting on a stuck request. */
	return sysfs_emit(buf, "RMXRO1 step=%u site=%u err=%d fault=%d bound=%d owned=%d stopped=%d "
			  "issued=%d done=%d denied=%d irqs=%d rescue=%d bad=%d hints=%d "
			  "identify=%d gpt=%d lp=%d system=%d pgpt=%d plp=%d psystem=%d "
			  "op=%u len=%u lba=%u result=%u ocs=%u seg=%u resid=%u stores=%u "
			  "hcs=%u ie=%u pending=%u detail=%u volume=%u\n",
			  READ_ONCE(rr.stage), READ_ONCE(rr.site), READ_ONCE(rr.error),
			  atomic_read(&rr.fault), !!READ_ONCE(rr.pdev),
			  READ_ONCE(rr.owned), READ_ONCE(rr.stopped),
			  atomic_read(&rr.issued), atomic_read(&rr.completed), atomic_read(&rr.denied),
			  atomic_read(&rr.irqs), atomic_read(&rr.rescues), atomic_read(&rr.bad),
			  atomic_read(&rr.hints), atomic_read(&rr.count[RO_IDENTIFY]),
			  atomic_read(&rr.count[RO_GPT]), atomic_read(&rr.count[RO_LP]),
			  atomic_read(&rr.count[RO_SYSTEM]), atomic_read(&rr.pages[RO_GPT]),
			  atomic_read(&rr.pages[RO_LP]), atomic_read(&rr.pages[RO_SYSTEM]),
			  READ_ONCE(rr.last_op), READ_ONCE(rr.last_len), READ_ONCE(rr.last_lba),
			  READ_ONCE(rr.last_result), READ_ONCE(rr.last_ocs), READ_ONCE(rr.last_seg),
			  READ_ONCE(rr.last_resid), READ_ONCE(rr.io.stores), READ_ONCE(rr.io.hcs),
			  READ_ONCE(rr.io.ie), READ_ONCE(rr.io.pending), READ_ONCE(rr.reply_detail),
			  READ_ONCE(rr.volume));
}

static ssize_t rmx_ro_step_store(struct kobject *k, struct kobj_attribute *a,
				 const char *buf, size_t count)
{
	struct rmx_ro_range r;
	char suffix;
	int err = -EINVAL;
	u32 target;

	if (!uid_eq(current_euid(), GLOBAL_ROOT_UID) || !count || count > 64)
		return -EPERM;
	target = buf[0] - '0';
	if (target == 2) {
		if (sscanf(buf, "2 %u %u %u %u %u%c", &r.blocks, &r.super, &r.span,
			   &r.offset, &r.count, &suffix) != 5 || !rmx_range_valid(&r))
			return -EINVAL;
	} else if (count != 1 || (target != 3 && target != 4 && target != 5 && target != 6 && target != 9)) {
		return -EINVAL;
	}
	mutex_lock(&rmx_ro_lock);
	if (rr.stage >= 9)
		goto out;
	if (target == 9 && rr.owned) {
		err = rmx_ro_stop();
		if (err)
			rmx_fault(8);
		goto out;
	}
	if (rr.error || atomic_read(&rr.fault) || target != rr.stage + 1 || rr.volume)
		goto out;
	if (target == 2) {
		rr.range = r;
		err = rmx_ro_survey();
		if (!err)
			rr.stage = 2;
	} else if (target == 3) {
		WRITE_ONCE(rr.stage, 3);
		err = rmx_ro_scan();
	} else if (rr.owned && rr.site == 13 && !READ_ONCE(rr.hba->outstanding_reqs) &&
		   atomic_read(&rr.issued) == atomic_read(&rr.completed) &&
		   rmx_quiet(&rr.io, 1, 1, 1, 0) && rmx_owned(&rr.io)) {
#ifdef CONFIG_RMX_UFS_MTK_PM
		err = rmx_mtk_idle_window(target);
		if (err) {
			rr.error = err;
			goto out;
		}
#endif
		if (target == 6)
			WRITE_ONCE(rr.volume, true);
		else
			WRITE_ONCE(rr.stage, target);
		err = 0;
	} else {
		err = -EBUSY;
	}
	if (err)
		rr.error = err;
out:
	mutex_unlock(&rmx_ro_lock);
	return err ? err : (ssize_t)count;
}

static struct kobj_attribute rmx_ro_status_attr = __ATTR_RO(rmx_ro);
static struct kobj_attribute rmx_ro_step_attr = __ATTR_WO(rmx_ro_step);

static int rmx_ro_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct device_node *expected = of_find_node_by_path("/ufshci@11270000");
	bool match = np && np == expected;

	of_node_put(expected);
	if (!match || rr.pdev || !of_device_is_available(np))
		return -ENODEV;
	/* The platform bus set up OF DMA. Ownership and I/O still require
	 * an authenticated, ordered request after userspace starts.
	 */
	WRITE_ONCE(rr.pdev, pdev);
	return 0;
}

static const struct of_device_id rmx_ro_match[] = {
	{ .compatible = "mediatek,ufshci" }, { }
};

static struct platform_driver rmx_ro_driver = {
	.probe = rmx_ro_probe,
	.driver = {
		.name = "rmx-ufshcd-ro",
#ifdef CONFIG_RMX_UFS_MTK_PM
		.pm = &rmx_mtk_pm_ops,
#endif
		.of_match_table = rmx_ro_match,
		.suppress_bind_attrs = true,
	},
};

int __init rmx_ro_register(u32 cap)
{
	int err;

	BUILD_BUG_ON(PAGE_SIZE != 4096);
	rr.io = (struct rmx_handoff) {
		.cap = cap, .rd = rmx_readl, .wr = rmx_writel,
		.power = rmx_power, .settle = rmx_settle,
	};
	err = platform_driver_register(&rmx_ro_driver);
	if (err)
		return err;
	rr.stage = 1;
	err = sysfs_create_file(kernel_kobj, &rmx_ro_status_attr.attr);
	if (err)
		return err;
#ifdef CONFIG_RMX_UFS_MTK_PM
	err = sysfs_create_file(kernel_kobj, &rmx_mtk_attr.attr);
	if (err)
		return err;
#endif
	return sysfs_create_file(kernel_kobj, &rmx_ro_step_attr.attr);
}
