/* SPDX-License-Identifier: GPL-2.0-only */
/* Included in the pinned ACK ufshcd.c through ro-core.h in one opt-in build.
 * Controller and device reset, a fresh link and a complete initialization
 * handshake are mandatory. There is no path back to a bootloader link.
 */
#include <linux/arm-smccc.h>
#include <linux/pm_runtime.h>
#include "../host/ufs-mediatek-sip.h"
#include "mtk-link.h"
#include "mtk-mgmt.h"

#if !defined(CONFIG_PM) || !defined(CONFIG_ARM64) || !defined(CONFIG_HAVE_ARM_SMCCC) || \
	defined(CONFIG_PCI) || defined(CONFIG_SCSI_UFSHCD_PLATFORM) || defined(CONFIG_PHY_MTK_UFS)
#error Unexpected MT6885 platform
#endif

static struct rmx_link rmx_mtk;
static struct rmx_init_seq rmx_seq;
static struct task_struct *rmx_init_owner;
static bool rmx_pm_window;
static int rmx_pm_rc;
static u32 rmx_idle_mask, rmx_attention;

static void rmx_mtk_delay(u32 us)
{
	if (us <= 100)
		udelay(us);
	else
		usleep_range(us, us + us / 4);
}

#ifdef CONFIG_RMX_UFS_COLD
#include "mt6885-platform.h"
#endif

static int rmx_mtk_reset_pin(bool high)
{
	struct arm_smccc_res res;

	ufs_mtk_device_reset_ctrl(high, res);
	return (int)res.a0;
}

static void rmx_mtk_hci_pulse(void)
{
	/* INFRA_RST2_SET/CLR, UFSHCI bit only. No read-modify-write on
	 * shared set/clear banks. Do not interrupt the deassertion path.
	 */
	writel(BIT(15), rr.infra + 0x130);
	udelay(100);
	writel(BIT(15), rr.infra + 0x134);
	udelay(100);
}

static int rmx_mtk_notify(bool on)
{
	struct arm_smccc_res res;

	/* MT6885 firmware uses arg2=state and arg3=0. ON precedes the
	 * request, OFF follows the release and acknowledgement.
	 */
	ufs_mtk_ref_clk_notify(on, 0, res);
	return (int)res.a0;
}

static void rmx_mtk_start_hci(void)
{
	ufshcd_hba_start(rr.hba);
}

static void rmx_mtk_dispatch(u32 op, u32 attr, u32 arg)
{
	struct uic_command cmd = {
		.command = op,
		.argument1 = UIC_ARG_MIB(attr),
		.argument3 = arg,
	};

	lockdep_assert_held(&rr.hba->uic_cmd_mutex);
	__ufshcd_dispatch_uic_cmd(rr.hba, &cmd);
}

static const struct rmx_mtk_ops rmx_mtk_hw = {
	.delay = rmx_mtk_delay, .reset_pin = rmx_mtk_reset_pin,
	.hci_pulse = rmx_mtk_hci_pulse, .notify = rmx_mtk_notify,
	.hce_start = rmx_mtk_start_hci, .dispatch = rmx_mtk_dispatch,
#ifdef CONFIG_RMX_UFS_COLD
	.cold_cycle = rmx_board_cycle, .tune = rmx_board_tune,
#endif
};

static bool rmx_mtk_survey(struct rmx_handoff *o)
{
	BUILD_BUG_ON(MTK_SIP_UFS_CONTROL != 0xc2000276U);
	BUILD_BUG_ON(MTK_PA_PWR != PA_PWRMODE || MTK_SERIES != PA_HSSERIES ||
		     MTK_RXGEAR != PA_RXGEAR || MTK_TXGEAR != PA_TXGEAR ||
		     MTK_TXCONN != PA_CONNECTEDTXDATALANES || MTK_RXCONN != PA_CONNECTEDRXDATALANES);
	BUILD_BUG_ON(0x16 != UIC_CMD_DME_LINK_STARTUP || 0x17 != UIC_CMD_DME_HIBER_ENTER ||
		     0x18 != UIC_CMD_DME_HIBER_EXIT || ALIGNED_UPIU_SIZE != 512);
	if (rmx_mtk.io || rr.pdev->dev.pm_domain || pm_runtime_enabled(&rr.pdev->dev))
		return false;
	rmx_mtk.io = o;
	rmx_mtk.ops = &rmx_mtk_hw;
#ifdef CONFIG_RMX_UFS_COLD
	return rmx_board_survey(&rmx_mtk);
#else
	return rmx_mtk_inspect(&rmx_mtk);
#endif
}

static bool rmx_mtk_may_compose(struct ufs_hba *hba)
{
	return hba == rr.hba && current == READ_ONCE(rmx_init_owner) && !rmx_seq.failure &&
	       !rmx_mtk.line && rr.owned && !rmx_mtk.ready && rmx_mtk.live &&
	       rmx_mtk.phase >= 13 && rmx_mtk.phase <= 15 && !hba->scsi_host_added &&
	       !atomic_read(&rr.fault) && !hba->outstanding_reqs && hba->reserved_slot == 31 &&
	       !hba->mcq_enabled && rmx_seq.sent == rmx_seq.done && rmx_seq.next < M_INIT_DONE;
}

static bool rmx_mtk_utrd(struct ufs_hba *hba, struct ufshcd_lrb *lrb, bool done)
{
	const struct utp_transfer_req_desc *tr = lrb->utr_descriptor_ptr;
	dma_addr_t base = hba->ucdl_dma_addr + 31 * ufshcd_get_ucd_size(hba);
	const __le32 *dw = (const __le32 *)tr;

	return tr == hba->utrdl_base_addr + 31 && lrb->ucd_req_dma_addr == base &&
	       rmx_bus_span(base, 1024) && !lrb->cmd && lrb->task_tag == 31 && !lrb->lun &&
	       le32_to_cpu(dw[0]) == 0x11000000 && !dw[1] &&
	       le32_to_cpu(dw[2]) == (done ? 0 : 15) && !dw[3] &&
	       le64_to_cpu(tr->command_desc_base_addr) == base &&
	       le32_to_cpu(dw[6]) == 0x00800080 && le32_to_cpu(dw[7]) == 0x01000000;
}

/* ACK builds all five command types, copies the response and checks OCS.
 * Use a synchronous reserved slot while Linux IRQs and SCSI are still off.
 * Never clear or reuse a slot after an ambiguous completion.
 */
static int rmx_mtk_issue(struct ufs_hba *hba, struct ufshcd_lrb *lrb, u32 tag)
{
	struct rmx_init_seq *m = &rmx_seq;
	struct rmx_link *s = &rmx_mtk;
	const u8 *req = (const u8 *)lrb->ucd_req_ptr;
	const u8 *rsp = (const u8 *)lrb->ucd_rsp_ptr;
	unsigned int n;
	int err = -EIO;

#define MGMT_CHECK(cond) do { if (!(cond)) { m->failure = __LINE__; goto fail; } } while (0)
	if (!rmx_mtk_may_compose(hba) || tag != 31 || lrb != hba->lrb + 31) {
		rmx_deny_management();
		return -EPERM;
	}
	lockdep_assert_held(&hba->dev_cmd.lock);
	MGMT_CHECK(rmx_mtk_utrd(hba, lrb, false) && rmx_mtk_permit(m, req) &&
		   ((m->next == M_INIT_NOP && hba->dev_cmd.type == DEV_CMD_TYPE_NOP) ||
		    (m->next != M_INIT_NOP && hba->dev_cmd.type == DEV_CMD_TYPE_QUERY)));
	MGMT_CHECK(rmx_owned(&rr.io) && rmx_quiet(&rr.io, 1, 1, 0, 0));
	m->sent++;
	dma_wmb();
	ufshcd_writel(hba, BIT(31), REG_UTP_TRANSFER_REQ_DOOR_BELL);
	for (n = 0; n < 5000; n++) {
		u32 db = rmx_readl(RMX_TDB);

		s->irq = rmx_readl(RMX_IS);
		MGMT_CHECK(!(db & ~BIT(31)) && !(s->irq & ~1U) && !rmx_readl(RMX_MDB));
		if (!db && s->irq == 1)
			break;
		udelay(50);
	}
	MGMT_CHECK(n < 5000);
	dma_rmb();
	m->ocs = ufshcd_get_tr_ocs(lrb, NULL);
	MGMT_CHECK(rmx_quiet(&rr.io, 1, 1, 0, 1) && rmx_owned(&rr.io));
	rmx_writel(RMX_IS, 1);
	MGMT_CHECK(rmx_mtk_utrd(hba, lrb, true) && rmx_mtk_req(m->next, req) &&
		   rmx_mtk_response(m, rsp, rr.range.blocks) &&
		   rmx_quiet(&rr.io, 1, 1, 0, 0));
	err = ufshcd_dev_cmd_completion(hba, lrb);
	MGMT_CHECK(!err);
#undef MGMT_CHECK
	return 0;
fail:
	rmx_fault(10);
	return err ? err : -EIO;
}

static int rmx_mtk_descriptors(struct ufs_hba *hba)
{
	u8 data[QUERY_DESC_MAX_SIZE] = { };
	int len = sizeof(data);
	int rc;

	rc = __ufshcd_query_descriptor(hba, UPIU_QUERY_OPCODE_READ_DESC, QUERY_DESC_IDN_DEVICE,
				       0, 0, data, &len);
	if (!rc && len >= 19 && data[0] == len && !data[1]) {
		len = sizeof(data);
		rc = __ufshcd_query_descriptor(hba, UPIU_QUERY_OPCODE_READ_DESC,
					       QUERY_DESC_IDN_UNIT, 2, 0, data, &len);
		if (!rc && (len < 19 || data[0] != len || data[1] != 2))
			rc = -EIO;
	} else if (!rc) {
		rc = -EIO;
	}
	memzero_explicit(data, sizeof(data));
	return rc;
}

static int rmx_mtk_device(struct ufs_hba *hba)
{
	bool flag = true;
	ktime_t end;
	int rc;

	WRITE_ONCE(rmx_init_owner, current);
	hba->nop_out_timeout = NOP_OUT_TIMEOUT;
	ufshcd_dev_man_lock(hba);
	rc = ufshcd_exec_dev_cmd(hba, DEV_CMD_TYPE_NOP, hba->nop_out_timeout);
	ufshcd_dev_man_unlock(hba);
	if (rc)
		goto out;
	rmx_mtk.phase = 14;
	rc = ufshcd_query_flag(hba, UPIU_QUERY_OPCODE_SET_FLAG, QUERY_FLAG_IDN_FDEVICEINIT,
			       0, NULL);
	if (rc)
		goto out;
	end = ktime_add_ms(ktime_get(), FDEVICEINIT_COMPL_TIMEOUT);
	do {
		rc = ufshcd_query_flag(hba, UPIU_QUERY_OPCODE_READ_FLAG, QUERY_FLAG_IDN_FDEVICEINIT,
				       0, &flag);
		if (rc)
			goto out;
		if (!flag)
			break;
		usleep_range(1000, 1500);
	} while (ktime_before(ktime_get(), end));
	if (flag) {
		rc = -ETIMEDOUT;
		goto out;
	}
	rmx_mtk.phase = 15;
	rc = rmx_mtk_descriptors(hba);
	if (!rc && rmx_mtk_complete(&rmx_seq))
		rmx_mtk.phase = 16;
	else if (!rc)
		rc = -EIO;
out:
	WRITE_ONCE(rmx_init_owner, NULL);
	return rc > 0 ? -EIO : rc;
}

static int rmx_mtk_suspend_link(void)
{
	bool ok;

	mutex_lock(&rr.hba->uic_cmd_mutex);
	ok = rmx_mtk_sleep(&rmx_mtk);
	mutex_unlock(&rr.hba->uic_cmd_mutex);
	if (ok)
		ufshcd_set_link_hibern8(rr.hba);
	return ok ? 0 : -EIO;
}

static int rmx_mtk_resume_link(void)
{
	bool ok;

	mutex_lock(&rr.hba->uic_cmd_mutex);
	ok = rmx_mtk_wake(&rmx_mtk);
	mutex_unlock(&rr.hba->uic_cmd_mutex);
	if (ok)
		ufshcd_set_link_active(rr.hba);
	return ok ? 0 : -EIO;
}

static int rmx_mtk_runtime_suspend(struct device *dev)
{
	if (!READ_ONCE(rmx_pm_window) || !rr.hba || dev != rr.hba->dev ||
	    rr.hba->scsi_host_added || rmx_mtk.pm_events || !rmx_mtk_complete(&rmx_seq))
		return -EBUSY;
	rmx_mtk.pm_events++;
	return rmx_mtk_suspend_link();
}

static int rmx_mtk_runtime_resume(struct device *dev)
{
	if (!READ_ONCE(rmx_pm_window) || !rr.hba || dev != rr.hba->dev ||
	    rr.hba->scsi_host_added || rmx_mtk.pm_events != 1 || rmx_mtk.pm_up)
		return -EBUSY;
	rmx_mtk.pm_up++;
	return rmx_mtk_resume_link();
}

static const struct dev_pm_ops rmx_mtk_pm_ops = {
	.runtime_suspend = rmx_mtk_runtime_suspend,
	.runtime_resume = rmx_mtk_runtime_resume,
};

/* Test both real PM-core callbacks before creating children. Afterwards
 * keep the HCI runtime-active and use only the serialized link power path.
 * Do not ignore the PM status of an installed SCSI child.
 */
static int rmx_mtk_runtime_test(struct device *dev)
{
	int rc;

	if (pm_runtime_enabled(dev) || dev->pm_domain)
		return -EBUSY;
	pm_runtime_get_noresume(dev);
	rc = pm_runtime_set_active(dev);
	if (rc) {
		pm_runtime_put_noidle(dev);
		return rc;
	}
	pm_runtime_enable(dev);
	WRITE_ONCE(rmx_pm_window, true);
	rc = pm_runtime_put_sync_suspend(dev);
	if (rc < 0 || !pm_runtime_suspended(dev) || rmx_mtk.phase != 23) {
		pm_runtime_get_noresume(dev);
		rc = rc < 0 ? rc : -EIO;
	} else {
		usleep_range(5000, 6000);
		rc = pm_runtime_resume_and_get(dev);
		if (rc || !pm_runtime_active(dev) || rmx_mtk.phase != 20 ||
		    rmx_mtk.cycles != 1 || !rmx_mtk.pm_up)
			rc = rc < 0 ? rc : -EIO;
	}
	WRITE_ONCE(rmx_pm_window, false);
	return rc;
}

static int rmx_mtk_init_host(struct ufs_hba *hba)
{
	struct rmx_link *s = &rmx_mtk;
	bool ok;
	int rc;

	if (hba != rr.hba || s->phase != 2 || s->ready || s->line || rr.owned ||
	    hba->is_irq_enabled || hba->scsi_host_added || hba->outstanding_reqs ||
	    hba->reserved_slot != 31 || !rmx_mtk_reset(s))
		return -EIO;
	ufshcd_set_link_off(hba);
	mutex_lock(&hba->uic_cmd_mutex);
	ok = rmx_mtk_startup(s);
	mutex_unlock(&hba->uic_cmd_mutex);
	if (!ok)
		return -ENOLINK;
	ufshcd_init_pwr_info(hba);
	ufshcd_set_link_active(hba);
	dma_wmb();
	if (!rmx_mtk_lists(s))
		return -EIO;
	rr.owned = true;
	rc = rmx_mtk_device(hba);
	if (rc)
		return rc;
	ufshcd_set_ufs_dev_active(hba);
	mutex_lock(&hba->uic_cmd_mutex);
	ok = rmx_mtk_fast(s);
	mutex_unlock(&hba->uic_cmd_mutex);
	if (!ok)
		return -ENOLINK;
	hba->pwr_info = (struct ufs_pa_layer_attr){
		.gear_rx = s->gear, .gear_tx = s->gear, .lane_rx = s->lanes,
		.lane_tx = s->lanes, .pwr_rx = FAST_MODE, .pwr_tx = FAST_MODE,
		.hs_rate = PA_HS_MODE_B,
	};
	rmx_pm_rc = rmx_mtk_runtime_test(hba->dev);
	if (rmx_pm_rc)
		return rmx_pm_rc;
	if (s->restored != 1 || !rmx_mtk_complete(&rmx_seq) ||
	    !rmx_quiet(&rr.io, 1, 1, 0, 0) || !rmx_owned(&rr.io))
		return -EIO;
	rmx_idle_mask = BIT(3);
#ifdef CONFIG_RMX_UFS_COLD
	if (!rmx_board.complete || !rmx_cold_check(&rmx_board, 3))
		return -EIO;
#endif
	WRITE_ONCE(s->ready, true);
	return 0;
}

static int rmx_mtk_idle_window(u32 stage)
{
	struct ufs_hba *hba = rr.hba;
	struct rmx_link *s = &rmx_mtk;
	unsigned long flags;
	bool idle;
	int rc = -EBUSY;

	if (!hba || stage < 4 || stage > 6 || s->cycles != stage - 3 ||
	    !s->ready || !rr.owned || !hba->scsi_host_added || !hba->is_irq_enabled ||
	    !pm_runtime_active(hba->dev) || atomic_read(&rr.fault))
		return -EBUSY;
	scsi_block_requests(hba->host);
	spin_lock_irqsave(&hba->outstanding_lock, flags);
	idle = !hba->outstanding_reqs && atomic_read(&rr.completed) == atomic_read(&rr.issued);
	if (idle)
		WRITE_ONCE(s->ready, false);
	spin_unlock_irqrestore(&hba->outstanding_lock, flags);
	if (!idle || scsi_host_busy(hba->host))
		goto done;
	cancel_delayed_work_sync(&rr.check);
	disable_irq(rr.irq);
	hba->is_irq_enabled = false;
	if (atomic_read(&rr.fault) || !rmx_owned(&rr.io) || !rmx_quiet(&rr.io, 1, 1, 1, 0))
		goto done;
	rmx_put_reg(&rr.io, RMX_IE, 0);
	rc = rmx_mtk_suspend_link();
	if (rc)
		goto done;
	/* Dwell at three known idle boundaries, including a mounted volume. */
	if (stage == 6)
		msleep(1000);
	else
		msleep(stage == 5 ? 100 : 20);
	rc = rmx_mtk_resume_link();
	if (rc)
		goto done;
#ifdef CONFIG_RMX_UFS_COLD
	if (!rmx_cold_check(&rmx_board, stage)) {
		rc = -EIO;
		goto done;
	}
#endif
	if (atomic_read(&rr.fault) || s->cycles != stage - 2 ||
	    !rmx_owned(&rr.io) || !rmx_quiet(&rr.io, 1, 1, 0, 0)) {
		rc = -EIO;
		goto done;
	}
	rmx_put_reg(&rr.io, RMX_IE, 1);
	if (!rmx_quiet(&rr.io, 1, 1, 1, 0)) {
		rc = -EIO;
		goto done;
	}
	hba->is_irq_enabled = true;
	enable_irq(rr.irq);
	rmx_idle_mask |= BIT(stage);
	WRITE_ONCE(s->ready, true);
done:
	if (rc)
		rmx_fault(11);
	scsi_unblock_requests(hba->host);
	return rc;
}

static bool rmx_mtk_attention(struct scsi_cmnd *cmd, const struct utp_upiu_rsp *p,
			      u32 seg, u32 resid, u32 ocs)
{
	const u8 *sense = p->sr.sense_data;

	if (rmx_attention || rr.stage != 3 || !rmx_mtk.ready || atomic_read(&rr.pages[RO_GPT]) ||
	    cmd->cmnd[0] != TEST_UNIT_READY || scsi_bufflen(cmd) ||
	    cmd->result != SAM_STAT_CHECK_CONDITION || ocs || resid ||
	    p->header.transaction_code != UPIU_TRANSACTION_RESPONSE ||
	    p->header.lun != 2 || p->header.task_tag || p->header.response > 1 ||
	    p->header.status != SAM_STAT_CHECK_CONDITION ||
	    (p->header.flags & (UPIU_RSP_FLAG_OVERFLOW | UPIU_RSP_FLAG_UNDERFLOW)) ||
	    seg != 20 || be16_to_cpu(p->sr.sense_data_len) != 18 ||
	    (sense[0] & 0x7f) != 0x70 || sense[7] < 6 || (sense[2] & 15) != 6 ||
	    sense[12] != 0x29 || sense[13])
		return false;
	rmx_attention++;
	return true;
}

/* Only cached observations. No device identity strings, request contents,
 * DMA addresses or memory/register interface exposed to the USB shell.
 */
static ssize_t rmx_mtk_show(struct kobject *k, struct kobj_attribute *attr, char *buf)
{
	struct rmx_link *s = &rmx_mtk;
	struct rmx_init_seq *m = &rmx_seq;
	int n = sysfs_emit(buf, "RMXMTK1");

#define OUT(key, val) n += sysfs_emit_at(buf, n, " " #key "=%u", (u32)READ_ONCE(val))
#define L(key) OUT(key, s->key)
#define M(key) OUT(key, m->key)
	L(phase); L(line); L(before_ce); L(before_cs); L(before_ref); L(running);
	L(disabled); L(pin); L(pulse); L(after_ce); L(down); L(up); L(start); L(live);
	L(irq); L(status); L(uic); L(uic_ok); L(op); L(attr); L(result); L(last); L(state);
	L(lpm); L(cg); L(pwm); L(connected); L(max_rx); L(max_tx); L(gear); L(rate);
	L(lanes); L(mode); L(ent); L(ext); L(clk_off); L(clk_on); L(cycles);
	L(gated); L(restored); L(pm_events); L(pm_up); L(line_reset); L(ready);
	L(low_rc); L(high_rc); L(off_rc); L(on_rc);
	OUT(pm_rc, rmx_pm_rc); OUT(mask, rmx_idle_mask); OUT(attention, rmx_attention);
	M(next); M(sent); M(done); M(nop); M(set); M(polls); M(clear); M(desc); M(unit);
	M(version); M(ocs); M(code); M(response); M(echo); M(seg); M(length); M(value); M(failure);
	L(h8_cs); L(awake_cs);
#undef M
#undef L
#undef OUT
	return n + sysfs_emit_at(buf, n, "\n");
}

static struct kobj_attribute rmx_mtk_attr = __ATTR_RO(rmx_mtk);
