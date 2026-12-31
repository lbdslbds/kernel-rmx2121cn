/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * MT6885 short-lived, cabled, inherited or independently restarted link.
 * The selection is fixed at build time. This is included
 * inside the pinned ufshcd.c only for the isolated read-only phone build.
 * All data use the host's queuecommand, UPIU, DMA mapper, single doorbell,
 * completion, SCSI midlayer and sd. No private READ implementation.
 */
#include <linux/irq.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include "ro-policy.h"
#include "ro-handoff.h"

#if !IS_ENABLED(CONFIG_RMX_UFS_RO) || !IS_ENABLED(CONFIG_SCSI_UFSHCD) || \
	IS_ENABLED(CONFIG_SCSI_UFSHCD_PLATFORM) || IS_ENABLED(CONFIG_PCI) || \
	IS_ENABLED(CONFIG_MODULES) || IS_ENABLED(CONFIG_SCSI_UFS_BSG) || \
	IS_ENABLED(CONFIG_IOMMU_SUPPORT) || IS_ENABLED(CONFIG_SCSI_UFS_CRYPTO)
#error Unexpected storage stack
#endif

struct rmx_ro_dev {
	struct platform_device *pdev;
	struct ufs_hba *hba;
	struct rmx_ro_range range;
	struct rmx_handoff io;
	void __iomem *infra, *top, *pll, *mmio;
	struct delayed_work check;
	u32 stage, site;
	int error, irq;
	bool owned, stopped, volume;
	atomic_t fault, denied, irqs, rescues, issued, completed, bad, hints;
	atomic_t count[5], pages[5];
	u32 last_op, last_len, last_lba, last_result, last_ocs, last_seg, last_resid;
	u32 reply_detail;
};

static struct rmx_ro_dev rr;
static DEFINE_MUTEX(rmx_ro_lock);
#ifdef CONFIG_RMX_UFS_COLD
#include "mt6885-phy.h"
#include "mt6885-power.h"
static struct rmx_cold rmx_board;
#endif

static u32 rmx_readl(u32 reg)
{
	return readl(rr.mmio + reg);
}

static void rmx_writel(u32 reg, u32 value)
{
	writel(value, rr.mmio + reg);
}

static bool rmx_power(void)
{
	/* An unused inline crypto engine may be gated in a cold handoff. */
	u32 gates = IS_ENABLED(CONFIG_RMX_UFS_COLD) ? 0x50003800U : 0x70003800U;

#ifdef CONFIG_RMX_UFS_COLD
	if (rmx_board.src.selected)
		return rmx_source_live(&rmx_board) &&
		       rmx_cold_mux(&rmx_board) == rmx_board.src.selected &&
		       rmx_cold_gates(&rmx_board) == (rmx_board.boot_gates & C_AES);
#endif
	return !(readl(rr.infra + 0xac) & gates) &&
	       !(readl(rr.infra + 0xc8) & BIT(5)) &&
	       ((readl(rr.top + 0xd0) >> 16) & 0x87) == 6 &&
	       (readl(rr.pll + 0x350) & 1) && (readl(rr.pll + 0x35c) & 3) == 1;
}

static void rmx_settle(void)
{
	usleep_range(100, 150);
}

static void rmx_fault(int n)
{
	atomic_cmpxchg(&rr.fault, 0, n);
}

static void rmx_deny_management(void)
{
	atomic_inc(&rr.denied);
	rmx_fault(1);
}

#ifdef CONFIG_RMX_UFS_MTK_PM
#include "mtk-init.h"
#endif

static enum rmx_ro_kind rmx_cdb(struct scsi_cmnd *cmd)
{
	u32 dir = cmd->sc_data_direction == DMA_NONE ? 0 :
		  cmd->sc_data_direction == DMA_FROM_DEVICE ? 1 : 2;

	return rmx_classify(&rr.range, READ_ONCE(rr.stage), cmd->device->lun, cmd->cmnd,
			    cmd->cmd_len, dir, scsi_bufflen(cmd));
}

static bool rmx_admit_cmd(struct ufs_hba *hba, struct scsi_cmnd *cmd, int tag)
{
	/* Do not overwrite the faulting command with a later rejected retry. */
	if (!atomic_read(&rr.fault)) {
		WRITE_ONCE(rr.last_op, cmd->cmnd[0]);
		WRITE_ONCE(rr.last_len, scsi_bufflen(cmd));
		if (cmd->cmnd[0] == READ_10 || cmd->cmnd[0] == READ_16)
			WRITE_ONCE(rr.last_lba, rmx_read_be32(cmd->cmnd + (cmd->cmnd[0] == READ_10 ? 2 : 6)));
	}
	if (hba != rr.hba || tag || cmd->device->channel || cmd->device->id ||
#ifdef CONFIG_RMX_UFS_MTK_PM
	    !READ_ONCE(rmx_mtk.ready) ||
#endif
	    hba->mcq_enabled || atomic_read(&rr.fault) || !READ_ONCE(rr.owned) ||
	    !rmx_cdb(cmd) || (scsi_cmd_to_rq(cmd)->cmd_flags & REQ_POLLED)) {
		atomic_inc(&rr.denied);
		rmx_fault(2);
		return false;
	}
	return true;
}

/* Check the actual UPIU, direction, all mapped PRDs and queue state again
 * under outstanding_lock immediately before the only doorbell store.
 */
static bool rmx_ring_ok(struct ufs_hba *hba, struct ufshcd_lrb *lrb)
{
	const struct utp_transfer_req_desc *tr = lrb->utr_descriptor_ptr;
	const struct utp_upiu_req *q = lrb->ucd_req_ptr;
	const struct ufshcd_sg_entry *p = lrb->ucd_prdt_ptr;
	struct scsi_cmnd *cmd = lrb->cmd;
	u32 n = le16_to_cpu(tr->prd_table_length), total = 0, bytes, i;
	enum rmx_ro_kind kind;

	if (!cmd || hba != rr.hba || lrb != hba->lrb || !rr.owned ||
#ifdef CONFIG_RMX_UFS_MTK_PM
	    !READ_ONCE(rmx_mtk.ready) ||
#endif
	    hba->outstanding_reqs || atomic_read(&rr.fault))
		return false;
	bytes = scsi_bufflen(cmd);
	kind = rmx_cdb(cmd);
	if (!kind || n > 32 || n > SG_ALL || lrb->task_tag || lrb->lun != 2 ||
	    tr->header.command_type != UTP_CMD_TYPE_UFS_STORAGE || tr->header.enable_crypto ||
	    tr->header.ehs_length || !tr->header.interrupt ||
	    tr->header.ocs != OCS_INVALID_COMMAND_STATUS ||
	    tr->header.data_direction != (bytes ? UTP_DEVICE_TO_HOST : UTP_NO_DATA_TRANSFER) ||
	    le64_to_cpu(tr->command_desc_base_addr) != hba->ucdl_dma_addr ||
	    le16_to_cpu(tr->response_upiu_offset) != ALIGNED_UPIU_SIZE / 4 ||
	    le16_to_cpu(tr->response_upiu_length) != ALIGNED_UPIU_SIZE / 4 ||
	    le16_to_cpu(tr->prd_table_offset) != ALIGNED_UPIU_SIZE / 2 ||
	    q->header.transaction_code != UPIU_TRANSACTION_COMMAND ||
	    q->header.lun != 2 || q->header.task_tag || q->header.data_segment_length ||
	    q->header.command_set_type != UPIU_COMMAND_SET_TYPE_SCSI ||
	    (q->header.flags & ~UPIU_CMD_FLAGS_CP) != (bytes ? UPIU_CMD_FLAGS_READ : 0) ||
	    be32_to_cpu(q->sc.exp_data_transfer_len) != bytes ||
	    memcmp(q->sc.cdb, cmd->cmnd, cmd->cmd_len))
		return false;
	for (i = 0; i < n; i++) {
		u32 size = le32_to_cpu(p[i].size) + 1;

		if (p[i].reserved || size > SZ_128K || !rmx_bus_span(le64_to_cpu(p[i].addr), size))
			return false;
		total += size;
	}
	if (total != ALIGN(bytes, 4) || !rmx_quiet(&rr.io, 1, 1, 1, 0) || !rmx_owned(&rr.io))
		return false;
	atomic_inc(&rr.count[kind]);
	atomic_add(bytes / 4096, &rr.pages[kind]);
	atomic_inc(&rr.issued);
	dma_wmb();
	return true;
}

static void rmx_reject_mapped(struct ufs_hba *hba, struct ufshcd_lrb *lrb)
{
	struct scsi_cmnd *cmd = lrb->cmd;

	atomic_inc(&rr.denied);
	rmx_fault(3);
	ufshcd_release_scsi_cmd(hba, lrb);
	set_host_byte(cmd, DID_BAD_TARGET);
	scsi_done(cmd);
}

static void rmx_watch_transfer(void)
{
	mod_delayed_work(system_wq, &rr.check, msecs_to_jiffies(100));
}

static void rmx_check_reply(struct ufshcd_lrb *lrb)
{
	struct scsi_cmnd *cmd = lrb->cmd;
	const struct utp_upiu_rsp *p = lrb->ucd_rsp_ptr;
	u32 seg = be16_to_cpu(p->header.data_segment_length);
	u32 resid = be32_to_cpu(p->sr.residual_transfer_count);
	u32 ocs = lrb->utr_descriptor_ptr->header.ocs;
	bool media = cmd->cmnd[0] == READ_10 || cmd->cmnd[0] == READ_16;

	WRITE_ONCE(rr.last_result, cmd->result);
	WRITE_ONCE(rr.last_ocs, ocs);
	WRITE_ONCE(rr.last_seg, seg);
	WRITE_ONCE(rr.last_resid, resid);
	/* Response byte and fixed-format sense key/ASC/ASCQ only. */
	if (cmd->result || p->header.response) {
		u32 detail = (u32)p->header.response << 24;

		if (p->header.status == SAM_STAT_CHECK_CONDITION &&
		    seg == 20 && be16_to_cpu(p->sr.sense_data_len) == 18 &&
		    (p->sr.sense_data[0] & 0x7e) == 0x70)
			detail |= ((p->sr.sense_data[2] & 15) << 16) |
				  (p->sr.sense_data[12] << 8) | p->sr.sense_data[13];
		WRITE_ONCE(rr.reply_detail, detail);
	}
	atomic_inc(&rr.completed);
	/* GOOD may include an HPB notification. The standard handler ignores
	 * its contents. Never request a mapping or derive an LBA from a hint.
	 */
	if (media && !cmd->result && seg == 20 && be16_to_cpu(p->sr.sense_data_len) == 18)
		atomic_inc(&rr.hints);
	if (cmd->result)
		atomic_inc(&rr.bad);
#ifdef CONFIG_RMX_UFS_MTK_PM
	/* Only a single power-on attention on the initial TEST UNIT READY.
	 * Pass the real SCSI status and sense to the midlayer for its retry.
	 */
	if (cmd->result || p->header.response) {
		if (!rmx_mtk_attention(cmd, p, seg, resid, ocs)) {
			rmx_fault(4);
			cmd->result = DID_BAD_TARGET << 16;
		}
		return;
	}
#endif
	if (ocs || p->header.transaction_code != UPIU_TRANSACTION_RESPONSE ||
	    p->header.task_tag != lrb->task_tag || p->header.lun != 2 ||
	    p->header.response || (p->header.flags & UPIU_RSP_FLAG_OVERFLOW) ||
	    seg > ALIGNED_UPIU_SIZE - 32 || resid > scsi_bufflen(cmd) ||
	    (media && (cmd->result || resid || (p->header.flags & UPIU_RSP_FLAG_UNDERFLOW)))) {
		rmx_fault(4);
		cmd->result = DID_BAD_TARGET << 16;
	}
}

static irqreturn_t rmx_ro_irq(int irq, void *data)
{
	struct ufs_hba *hba = data;
	u32 status = rmx_readl(RMX_IS);

	if (status & ~1U)
		rmx_fault(5);
	if (!(status & 1))
		return IRQ_NONE;
	rmx_writel(RMX_IS, 1);
	atomic_inc(&rr.irqs);
	dma_rmb();
	return ufshcd_transfer_req_compl(hba);
}

/* A missed level interrupt must never cause an abort, device reset or an
 * unmap while DMA might still be live. Only poll when the DB is clear.
 */
static void rmx_ro_check(struct work_struct *work)
{
	struct ufs_hba *hba = rr.hba;

	if (!READ_ONCE(hba->outstanding_reqs))
		return;
	disable_irq(rr.irq);
	if (READ_ONCE(hba->outstanding_reqs)) {
		if (!rmx_power() || rmx_readl(RMX_MDB) || (rmx_readl(RMX_IS) & ~1U))
			rmx_fault(6);
		else if (!rmx_readl(RMX_TDB)) {
			if (rmx_readl(RMX_IS) & 1)
				rmx_writel(RMX_IS, 1);
			dma_rmb();
			if (ufshcd_poll(hba->host, 0))
				atomic_inc(&rr.rescues);
		}
	}
	enable_irq(rr.irq);
	if (READ_ONCE(hba->outstanding_reqs) && !atomic_read(&rr.fault))
		rmx_watch_transfer();
}

static enum scsi_timeout_action rmx_ro_timeout(struct scsi_cmnd *cmd)
{
	rmx_fault(7);
	return SCSI_EH_RESET_TIMER;
}

/* Only LUN 2. No WLUN or task management. The optional restart variant
 * completes its restricted descriptor reads before adding a SCSI host.
 * Preserve the real UFSHCD host template and SCSI queueing operations.
 */
static int rmx_ro_survey(void)
{
	struct platform_device *pdev = rr.pdev;
	struct device *dev;
	struct resource *res;
	struct ufs_hba *hba;
	struct Scsi_Host *host;
	struct irq_data *data;
	int err;

	rr.site = 1;
	if (!pdev)
		return -ENODEV;
	dev = &pdev->dev;
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res || res->start != 0x11270000 || resource_size(res) != 0x2300 ||
	    dev->dma_range_map || of_property_present(dev->of_node, "iommus") ||
	    of_property_present(dev->of_node, "dma-ranges") ||
	    of_property_present(dev->of_node, "memory-region") ||
	    of_property_present(dev->of_node->parent, "dma-ranges") ||
	    of_property_present(dev->of_node->parent, "iommus"))
		return -EINVAL;
	rr.site = 2;
	rr.irq = platform_get_irq(pdev, 0);
	if (rr.irq <= 0)
		return -ENXIO;
	data = irq_get_irq_data(rr.irq);
	if (!data || irqd_to_hwirq(data) != 32 + 105 ||
	    irqd_get_trigger_type(data) != IRQ_TYPE_LEVEL_HIGH)
		return -EINVAL;
	rr.site = 3;
	rr.mmio = devm_ioremap_resource(dev, res);
	if (IS_ERR(rr.mmio))
		return PTR_ERR(rr.mmio);
	rr.infra = devm_ioremap(dev, 0x10001000, SZ_4K);
	rr.top = devm_ioremap(dev, 0x10000000, SZ_4K);
	rr.pll = devm_ioremap(dev, 0x1000c000, 0xe00);
	if (!rr.infra || !rr.top || !rr.pll)
		return -ENOMEM;
	rr.site = 4;
#ifdef CONFIG_RMX_UFS_MTK_PM
	if (!rmx_mtk_survey(&rr.io))
		return -EINVAL;
#else
	if (!rmx_survey(&rr.io))
		return -EINVAL;
#endif
	if (dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32)) ||
	    !dev->dma_mask || *dev->dma_mask != DMA_BIT_MASK(32) ||
	    dev->coherent_dma_mask != DMA_BIT_MASK(32))
		return -EINVAL;
	rr.site = 5;
	rmx_ro_template = ufshcd_driver_template;
	rmx_ro_template.sdev_groups = NULL;
	rmx_ro_template.eh_abort_handler = NULL;
	rmx_ro_template.eh_device_reset_handler = NULL;
	rmx_ro_template.eh_host_reset_handler = NULL;
	rmx_ro_template.eh_timed_out = rmx_ro_timeout;
	rmx_ro_template.mq_poll = NULL;
	rmx_ro_template.max_sectors = 256;
	rmx_ro_template.sg_tablesize = 32;
	rmx_ro_template.max_segment_size = SZ_128K;
	err = ufshcd_alloc_host(dev, &hba);
	if (err)
		return err;
	rr.hba = hba;
	dev_set_drvdata(dev, hba);
	hba->mmio_base = rr.mmio;
	hba->irq = rr.irq;
	hba->vps = &ufs_hba_vps;
	hba->quirks = UFSHCD_QUIRK_BROKEN_LSDBS_CAP | UFSHCD_QUIRK_BROKEN_INTR_AGGR;
	hba->ufs_version = ufshcd_get_ufs_version(hba);
	hba->intr_mask = UTP_TRANSFER_REQ_COMPL;
	spin_lock_init(&hba->clk_gating.lock);
	mutex_init(&hba->pm_qos_mutex);
	mutex_init(&hba->uic_cmd_mutex);
	mutex_init(&hba->dev_cmd.lock);
	mutex_init(&hba->ee_ctrl_mutex);
	mutex_init(&hba->wb_mutex);
	mutex_init(&to_hba_priv(hba)->ahit_mutex);
	init_completion(&hba->dev_cmd.complete);
	init_rwsem(&hba->clk_scaling_lock);
	sema_init(&hba->host_sem, 1);
	INIT_DELAYED_WORK(&rr.check, rmx_ro_check);
	rr.site = 6;
	if (hba->ufs_version != ufshci_version(2, 0) || ufshcd_hba_capabilities(hba) ||
	    hba->capabilities != rr.io.cap || hba->nutrs != 32 || hba->nutmrs != 8 ||
	    !hba->lsdb_sup || hba->mcq_sup || hba->caps)
		return -EINVAL;
	err = ufshcd_memory_alloc(hba);
	if (err)
		return err;
	rr.site = 7;
	if (!rmx_bus_span(hba->utrdl_dma_addr, hba->nutrs * sizeof(*hba->utrdl_base_addr)) ||
	    !rmx_bus_span(hba->utmrdl_dma_addr, hba->nutmrs * sizeof(*hba->utmrdl_base_addr)) ||
	    !rmx_bus_span(hba->ucdl_dma_addr, hba->nutrs * ufshcd_get_ucd_size(hba)))
		return -ERANGE;
	rr.io.tr = hba->utrdl_dma_addr;
	rr.io.tm = hba->utmrdl_dma_addr;
	ufshcd_host_memory_configure(hba);
	host = hba->host;
	host->nr_maps = 1;
	host->can_queue = 1;
	host->cmd_per_lun = 1;
	host->max_id = UFSHCD_MAX_ID;
	host->max_lun = 3;
	host->max_channel = UFSHCD_MAX_CHANNEL;
	host->unique_id = host->host_no;
	host->max_cmd_len = UFS_CDB_SIZE;
	rr.site = 8;
	return 0;
}

static int rmx_ro_scan(void)
{
	struct ufs_hba *hba = rr.hba;
	int err;

	rr.site = 9;
	dma_wmb();
#ifdef CONFIG_RMX_UFS_MTK_PM
	err = rmx_mtk_init_host(hba);
	if (err)
		return err;
#else
	if (!rmx_start_queues(&rr.io))
		return -EIO;
	rr.owned = true;
#endif
	rr.site = 10;
	err = devm_request_threaded_irq(hba->dev, rr.irq, ufshcd_intr, rmx_ro_irq,
					IRQF_ONESHOT, "rmx-ufshcd-ro", hba);
	if (err)
		return err;
	hba->is_irq_enabled = true;
	if (!rmx_quiet(&rr.io, 1, 1, 0, 0) || !rmx_owned(&rr.io))
		return -EBUSY;
	rmx_put_reg(&rr.io, RMX_IE, 1);
	if (!rmx_quiet(&rr.io, 1, 1, 1, 0))
		return -EIO;
	ufshcd_set_ufs_dev_active(hba);
	ufshcd_set_link_active(hba);
	hba->ufshcd_state = UFSHCD_STATE_OPERATIONAL;
	rr.site = 11;
	err = ufshcd_add_scsi_host(hba);
	if (err)
		return err;
	rr.site = 12;
	err = scsi_add_device(hba->host, 0, 0, 2);
	if (!err)
		rr.site = 13;
	return err;
}

static int rmx_ro_stop(void)
{
	struct ufs_hba *hba = rr.hba;
	unsigned long flags;
	u32 ie;
	bool idle;

	if (!rr.owned || !hba)
		return -ENODEV;
	/* Block any later ring under the same lock as the final check. */
	spin_lock_irqsave(&hba->outstanding_lock, flags);
	idle = !hba->outstanding_reqs && atomic_read(&rr.issued) == atomic_read(&rr.completed);
	if (idle)
		WRITE_ONCE(rr.stage, 9);
	spin_unlock_irqrestore(&hba->outstanding_lock, flags);
	if (!idle)
		return -EBUSY;
	cancel_delayed_work_sync(&rr.check);
	if (hba->is_irq_enabled)
		disable_irq(rr.irq);
	ie = rmx_readl(RMX_IE);
	if (ie > 1 || !rmx_owned(&rr.io) || !rmx_quiet(&rr.io, 1, 1, ie, 0))
		return -EIO;
	if (ie)
		rmx_put_reg(&rr.io, RMX_IE, 0);
	if (!rmx_halt(&rr.io))
		return -EIO;
	rr.owned = false;
	rr.stopped = true;
#ifdef CONFIG_RMX_UFS_COLD
	if (!rmx_cold_check(&rmx_board, 9))
		return -EIO;
#endif
#ifdef CONFIG_RMX_UFS_MTK_PM
	WRITE_ONCE(rmx_mtk.ready, false);
	rmx_mtk.live = 0;
	if (!rr.error && !atomic_read(&rr.fault))
		rmx_mtk.phase = 29;
#endif
	return 0;
}
