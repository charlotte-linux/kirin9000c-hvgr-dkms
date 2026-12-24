/*
 * Copyright (c) Hisilicon Technologies Co., Ltd. 2021-2022. All rights reserved.
 *
 * This program is free software and is provided to you under the terms of the
 * GNU General Public License version 2 as published by the Free Software
 * Foundation, and any use by you of this program is subject to the terms
 * of such GNU licence.
 */

#include "hvgr_cq.h"

#include <linux/kernel.h>
#include <linux/delay.h>
#include <linux/dma-buf.h>
#include <linux/dma-fence.h>
#include <linux/dma-fence-array.h>
#include <linux/dma-resv.h>
#include <linux/file.h>
#include <linux/jiffies.h>
#include <linux/slab.h>
#include <linux/sync_file.h>
#include <linux/workqueue.h>
#include <securec.h>

#include "hvgr_regmap.h"
#include "hvgr_dm_api.h"
#include "hvgr_datan_api.h"
#include "hvgr_sch_api.h"
#include "hvgr_log_api.h"
#include "hvgr_pm_api.h"
#include "hvgr_mem_api.h"
#include "hvgr_asid_api.h"

#include "hvgr_kmd_defs.h"
#include "hvgr_cq_driver_base.h"
#include "hvgr_msync.h"
#include "hvgr_cq_queue.h"
#include "hvgr_cq_schedule.h"
#include "hvgr_cq_debug_switch.h"
#include "hvgr_ctx_sched.h"
#include "hvgr_softjob.h"
#include "hvgr_ksync.h"
#include "hvgr_protect_mode.h"
#include "hvgr_cq_driver_adapt.h"
#include "hvgr_cq_schedule.h"
#include "hvgr_ksync_dma_fence.h"
#include "hvgr_softjob.h"

#define SUB_MODULE_GPUJOB  0
#define SUB_MODULE_SOFTJOB 1

void hvgr_sch_switch_on_request(struct hvgr_device *gdev)
{
	hvgr_info(gdev, HVGR_CQ, "%s submit_allow=%d,sch_switch_kref=%d.\n", __func__,
		gdev->cq_dev.submit_allow, atomic_read(&gdev->cq_dev.sch_switch_kref));

	if (atomic_inc_return(&gdev->cq_dev.sch_switch_kref) == 1)
		gdev->cq_dev.submit_allow = true;
}

void hvgr_sch_switch_off_request(struct hvgr_device *gdev)
{
	hvgr_info(gdev, HVGR_CQ, "%s submit_allow=%d,sch_switch_kref=%d.\n", __func__,
		gdev->cq_dev.submit_allow, atomic_read(&gdev->cq_dev.sch_switch_kref));
	if (atomic_dec_return(&gdev->cq_dev.sch_switch_kref) == 0)
		gdev->cq_dev.submit_allow = false;
}

long hvgr_ioctl_alloc_cq(struct hvgr_ctx * const ctx, union hvgr_ioctl_para_alloc_cq * const para)
{
	struct hvgr_cq_ctx *cq_ctx = NULL;
#if defined(HVGR_SCHTIME_SHOW) && HVGR_SCHTIME_SHOW
	struct hvgr_cq_dev *gcqctx = NULL;
	struct cq_dfx_time *cq_schtime_dfx = NULL;
#endif

	if ((ctx == NULL) || (para == NULL))
		return -1;

	if (para->in.priority >= CQ_PRIORITY_MAX) {
		hvgr_err(ctx->gdev, HVGR_CQ, "priority=%d\n", para->in.priority);
		return -EINVAL;
	}

	mutex_lock(&ctx->ctx_lock);
	cq_ctx = hvgr_cq_alloc_queue(ctx, para->in.bind_softq, para->in.all_entry_size,
		para->in.priority);
	if (cq_ctx == NULL) {
		mutex_unlock(&ctx->ctx_lock);
		return -1;
	}

#if defined(HVGR_SCHTIME_SHOW) && HVGR_SCHTIME_SHOW
	gcqctx = &cq_ctx->ctx->gdev->cq_dev;
	cq_schtime_dfx = &cq_ctx->cq_schtime_dfx;
	cq_schtime_dfx->sch_is_free = false;
	cq_schtime_dfx->submit_is_first = false;
	cq_schtime_dfx->bind_count = 0;
	cq_schtime_dfx->unbind_count = 0;

	if (gcqctx->sch_time_enable) {
		cq_schtime_dfx->alloc_time = ktime_to_ns(ktime_get());
		cq_ctx->cq_sch_state_type = HVGR_CQ_ALLOC_STATE;
	}
#endif

	para->out.queue_id = cq_ctx->queue_id;
	para->out.gpu_status_addr = ptr_to_u64(cq_ctx->cq_status_area->uva);
	para->out.sw_wr_context_addr = cq_ctx->sw_ctx_addr;
	para->out.cq_entry_addr = cq_ctx->cq_entry_base_uva;

	mutex_unlock(&ctx->ctx_lock);
	return 0;
}

long hvgr_ioctl_free_cq(struct hvgr_ctx * const ctx, union hvgr_ioctl_para_free_cq * const para)
{
	struct hvgr_cq_ctx *cq_ctx = NULL;

	if ((ctx == NULL) || (para == NULL))
		return -EINVAL;

	mutex_lock(&ctx->ctx_lock);
	cq_ctx = hvgr_cq_find_cqctx(ctx, para->in.queue_id);
	if (cq_ctx == NULL) {
		hvgr_err(ctx->gdev, HVGR_CQ, "ctx has freed\n");
		mutex_unlock(&ctx->ctx_lock);
		return -EINVAL;
	}

	hvgr_cq_schedule_unsubmit(ctx, cq_ctx);
	hvgr_cq_free_queue(ctx, cq_ctx);
	mutex_unlock(&ctx->ctx_lock);
	return 0;
}

long hvgr_ioctl_submit_cq(struct hvgr_ctx * const ctx, union hvgr_ioctl_para_submit_cq * const para)
{
	long ret;

	if ((ctx == NULL) || (para == NULL))
		return -1;

	mutex_lock(&ctx->ctx_lock);
	ret = hvgr_cq_schedule_submit(ctx, para->in.queue_id);
	mutex_unlock(&ctx->ctx_lock);

	return ret;
}

int hvgr_cq_dev_init(struct hvgr_device * const gdev)
{
	long ret;
	struct hvgr_cq_dev *cqdev = NULL;

	if (gdev == NULL)
		return -1;

	cqdev = &gdev->cq_dev;
	gdev->sch_dev.sch_sub_dev.cq_dev = cqdev;
	(void)memset_s(cqdev, sizeof(*cqdev), 0, sizeof(*cqdev));
	cqdev->fence_timeout_enable = true;
	cqdev->semp_timeout_enable = true;
	cqdev->entry_timeout_switch = CQ_ENTRY_TIMEOUT_SWITCH;
	cqdev->cq_suspend = false;
	hvgr_info(gdev, HVGR_CQ, "%s submit_allow=%d,sch_switch_kref=%d.\n", __func__,
		gdev->cq_dev.submit_allow, atomic_read(&gdev->cq_dev.sch_switch_kref));
	atomic_set(&gdev->cq_dev.sch_switch_kref, 0);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
	ida_init(&cqdev->queue_ida);
#endif
	if (hvgr_fence_slab_init() != 0)
		return -1;

	if (hvgr_token_cb_data_slab_init() != 0)
		return -1;

	ret = hvgr_cq_schedule_init(gdev);
	if (ret != 0)
		return (int)ret;

	hvgr_cq_enable(gdev, HVGR_SCH_MODE_CQ, HVGR_SCH_SUBMIT_ALLOW);
	hvgr_cq_intr_switch(gdev, HVGR_SCH_INTRENABLE);
	init_waitqueue_head(&cqdev->stop_queue_done_wait);

	if (hvgr_cq_register_irq(gdev) != 0)
		return -1;

	if (hvgr_register_irq(gdev, JOB_IRQ, hvgr_job_irq_handler) != 0)
		return -1;

	gdev->cq_dev.queue_fault_wq = alloc_workqueue(
		"cq_fault_wait", WQ_UNBOUND, 1);
	if (gdev->cq_dev.queue_fault_wq == NULL)
		return -1;

	gdev->cq_dev.entry_dump_wq = alloc_workqueue("cq_entry_dump", WQ_UNBOUND, 1);
	if (gdev->cq_dev.entry_dump_wq == NULL)
		return -1;

#ifdef CONFIG_DFX_DEBUG_FS
	(void)hvgr_cq_debugfs_init(gdev);
#endif

	return 0;
}

void hvgr_cq_dev_term(struct hvgr_device * const gdev)
{
	hvgr_fence_slab_term();
	hvgr_token_cb_data_slab_term();
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
	ida_destroy(&gdev->cq_dev.queue_ida);
#endif
	if (gdev->cq_dev.queue_fault_wq != NULL) {
		destroy_workqueue(gdev->cq_dev.queue_fault_wq);
		gdev->cq_dev.queue_fault_wq = NULL;
	}

	if (gdev->cq_dev.entry_dump_wq != NULL) {
		destroy_workqueue(gdev->cq_dev.entry_dump_wq);
		gdev->cq_dev.entry_dump_wq = NULL;
	}
}

void hvgr_cq_enable(struct hvgr_device * const gdev, uint32_t mode, uint32_t sch_flag)
{
	struct hvgr_cq_dev *gcqctx = &gdev->cq_dev;
	unsigned long flags;

	hvgr_cq_hwcfg_init(gdev, mode);

	spin_lock_irqsave(&gcqctx->schedule_lock, flags);
	gcqctx->fault_type = CQ_FAULT_NO_FAULT;
	gcqctx->gpu_sch_sts = HVGR_GPU_IDLE;
	if (sch_flag == HVGR_SCH_SUBMIT_ALLOW) {
		hvgr_info(gdev, HVGR_CQ, "%s submit_allow=%d,sch_switch_kref=%d.\n", __func__,
			gdev->cq_dev.submit_allow, atomic_read(&gdev->cq_dev.sch_switch_kref));
		hvgr_sch_switch_on_request(gdev);
	}
	spin_unlock_irqrestore(&gcqctx->schedule_lock, flags);
}

long hvgr_cq_ctx_init(struct hvgr_ctx * const ctx)
{
	struct hvgr_cq_ctx_data *cqctl = &ctx->ctx_cq;

	if (cqctl == NULL)
		return -1;

	(void)memset_s(cqctl, sizeof(*cqctl), 0, sizeof(*cqctl));

	spin_lock_init(&cqctl->callback_lock);
	spin_lock_init(&cqctl->semp_lock);
	spin_lock_init(&cqctl->event_lock);
	mutex_init(&cqctl->event_data_lock);

	hvgr_ksync_init(ctx);
	atomic64_set(&cqctl->submit_seq, 0);
	init_waitqueue_head(&cqctl->submit_wq);

	if (hvgr_token_init(ctx) != 0)
		return -1;

	atomic_set(&ctx->ctx_cq.trigger_total_cnt, 0);
	atomic_set(&ctx->ctx_cq.wait_total_cnt, 0);
	atomic_set(&ctx->ctx_cq.trigger_uncomplte_cnt, 0);
	atomic_set(&ctx->ctx_cq.wait_uncomplte_cnt, 0);
	atomic_set(&ctx->ctx_cq.trigger_complte_cnt, 0);
	atomic_set(&ctx->ctx_cq.wait_complte_cnt, 0);

	atomic_set(&ctx->softq_closed, false);
	ctx->ctx_cq.err_disp = false;
	return 0;
}

void hvgr_cq_ctx_term(struct hvgr_ctx * const ctx)
{
	mutex_lock(&ctx->ctx_lock);
	hvgr_cq_unsubmit_all_queue(ctx);
	hvgr_token_term(ctx);
	hvgr_cq_free_all_queue(ctx);
	hvgr_msync_term(ctx);
	mutex_unlock(&ctx->ctx_lock);
	kmd_ctx_sched_remove_ctx(ctx);
}

long hvgr_ioctl_cq_clear_err(struct hvgr_ctx * const ctx,
	union hvgr_ioctl_cq_clear_err * const para)

{
	long ret;
	struct hvgr_cq_dev *gcqctx = NULL;

	if (ctx == NULL)
		return -1;

	gcqctx = &ctx->gdev->cq_dev;

	mutex_lock(&gcqctx->err_recover_lock);
	ret = hvgr_cq_clear_err(ctx, para->in.queue_id);
	mutex_unlock(&gcqctx->err_recover_lock);

	return ret;
}

long hvgr_ioctl_cq_set_hold_en_info(struct hvgr_ctx * const ctx,
	union hvgr_ioctl_para_hold_en_info * const para)
{
	uint32_t token;
	enum protect_flag flag;

	token = para->in.hold_en_token;
	flag = (enum protect_flag)para->in.protect_flag;
	if (((flag != CQ_PROTECT_MODE_IN) && (flag != CQ_PROTECT_MODE_OUT)) ||
		!hvgr_token_is_valid(ctx, token)) {
		hvgr_err(ctx->gdev, HVGR_CQ,
			"%s flag %d or token %d not right ", __func__, flag, token);
		return -1;
	}

	if (!hvgr_token_register_hold_en_info(ctx, token, flag, NULL)) {
		hvgr_err(ctx->gdev, HVGR_CQ,
			"%s hold_en with token=%d register repeatly", __func__, token);
		return -1;
	}

	return 0;
}

long hvgr_ioctl_init_entry_addr(struct hvgr_ctx * const ctx,
	union hvgr_ioctl_para_init_entry_addr * const para)
{
	if ((ctx == NULL) || (para == NULL))
		return -EINVAL;

	mutex_lock(&ctx->ctx_lock);
	if (ctx->jcd_area == NULL || ctx->jcd_addr == NULL || ctx->jsx_jcd == 0)
		if (hvgr_mem_protect_jcd_init(ctx) != 0) {
			hvgr_err(ctx->gdev, HVGR_CQ, "%s JCD init failed. jcd_count=%d",
				__func__, ctx->gdev->cq_dev.jcd_count);
			mutex_unlock(&ctx->ctx_lock);
			return -EINVAL;
		}

	mutex_unlock(&ctx->ctx_lock);
	return 0;
}

#if defined(HVGR_SUPPORT_SPEC_LOW) && HVGR_SUPPORT_SPEC_LOW != 0
long hvgr_ioctl_mod_queue_priv(struct hvgr_ctx * const ctx,
	union hvgr_ioctl_para_mod_queue_priv * const para)
{
	struct hvgr_cq_ctx *cq_ctx = NULL;
	struct hvgr_cq_dev *gcqctx = NULL;
	unsigned long flags;
	bool exist = false;

	if ((ctx == NULL) || (para == NULL))
		return -EINVAL;

	gcqctx = &ctx->gdev->cq_dev;

	mutex_lock(&ctx->ctx_lock);
	cq_ctx = hvgr_cq_find_cqctx(ctx, para->in.queue_id);
	if (cq_ctx == NULL) {
		hvgr_err(ctx->gdev, HVGR_SPEC_LOW, "%s can not find cqctx.\n", __func__);
		goto exit;
	}

	if (cq_ctx->mod_priv_his) {
		mutex_unlock(&ctx->ctx_lock);
		return 0;
	}

	if (cq_ctx->priority != CQ_PRIORITY_LOW) {
		hvgr_err(ctx->gdev, HVGR_SPEC_LOW, "%s priority=%d, mod_priv_his=%d.\n",
			__func__, cq_ctx->priority, cq_ctx->mod_priv_his);
		goto exit;
	}

	spin_lock_irqsave(&gcqctx->schedule_lock, flags);
	exist = hvgr_cq_schedule_find_queue(gcqctx, cq_ctx);

	cq_ctx->mod_priv_his = true;
	cq_ctx->priority = CQ_PRIORITY_SPECIAL_LOW;

	if (exist) {
		list_del(&cq_ctx->pending_item);
		(void)hvgr_cq_schedule_enqueue(gcqctx, cq_ctx);
	}
	spin_unlock_irqrestore(&gcqctx->schedule_lock, flags);

	hvgr_info(ctx->gdev, HVGR_SPEC_LOW, "%s ctx_%u qid=%d mod to CQ_PRIORITY_SPECIAL_LOW.\n",
		__func__, ctx->id, cq_ctx->queue_id);
	mutex_unlock(&ctx->ctx_lock);
	return 0;
exit:
	mutex_unlock(&ctx->ctx_lock);
	return -EINVAL;
}
#endif

void hvgr_cq_intr_switch(struct hvgr_device * const gdev, uint32_t flag)
{
	if (flag == HVGR_SCH_INTRDISABLE)
		hvgr_cq_int_operate(gdev, 0);
	else
		hvgr_cq_int_operate(gdev, CQ_IRQ_MASK_VALUE);
}

/* ==================== CQ dma_fence / dma_resv sync export ==================== */

#define HVGR_CQ_RESV_FENCE_TIMEOUT_MS   2000U
#define HVGR_CQ_RESV_FENCE_WATCHDOG_MS  500U

struct hvgr_cq_resv_fence {
	struct dma_fence base;
	struct list_head node;
	struct list_head active_node;
	struct hvgr_cq_ctx *cq_ctx;
	uint32_t submit_put_index;
	unsigned long expire_jiffies;
};

static DEFINE_SPINLOCK(hvgr_cq_resv_fence_lock);

static const char *hvgr_cq_resv_get_driver_name(struct dma_fence *fence)
{
	return "hvgr";
}

static const char *hvgr_cq_resv_get_timeline_name(struct dma_fence *fence)
{
	return "hvgr-cq";
}

static bool hvgr_cq_resv_enable_signaling(struct dma_fence *fence)
{
	struct hvgr_cq_resv_fence *rf =
		container_of(fence, struct hvgr_cq_resv_fence, base);

	/* fence->lock (hvgr_cq_resv_fence_lock) is held by caller */
	if (rf->cq_ctx != NULL)
		atomic_set(&rf->cq_ctx->resv_fence_wanted, 1);
	return true;
}

static void hvgr_cq_resv_fence_release(struct dma_fence *fence)
{
	struct hvgr_cq_resv_fence *rf =
		container_of(fence, struct hvgr_cq_resv_fence, base);

	kfree_rcu(rf, base.rcu);
}

static const struct dma_fence_ops hvgr_cq_resv_fence_ops = {
	.get_driver_name = hvgr_cq_resv_get_driver_name,
	.get_timeline_name = hvgr_cq_resv_get_timeline_name,
	.enable_signaling = hvgr_cq_resv_enable_signaling,
	.wait = dma_fence_default_wait,
	.release = hvgr_cq_resv_fence_release,
};

static inline bool hvgr_cq_ring_index_reached(uint32_t get_idx, uint32_t target_put)
{
	uint32_t diff = (get_idx - target_put) & (CQ_QUEUE_ENTRY_NUMBER - 1U);

	return diff < (CQ_QUEUE_ENTRY_NUMBER / 2U);
}

/*
 * Must be called with gdev->cq_dev.schedule_lock held.
 */
bool hvgr_cq_resv_fence_has_ready_locked(struct hvgr_cq_ctx * const cq_ctx)
{
	struct hvgr_cq_resv_fence *rf = NULL;

	if (unlikely(cq_ctx == NULL || cq_ctx->sw_wr_ctx == NULL ||
		cq_ctx->resv_fence_list.next == NULL ||
		list_empty(&cq_ctx->resv_fence_list)))
		return false;

	rf = list_first_entry(&cq_ctx->resv_fence_list,
		struct hvgr_cq_resv_fence, node);
	return hvgr_cq_ring_index_reached(cq_ctx->sw_wr_ctx->queue_get_index,
		rf->submit_put_index);
}

/*
 * Must be called with gdev->cq_dev.schedule_lock held.
 * Moves completed fences into done_list; caller MUST signal them outside schedule_lock.
 */
void hvgr_cq_resv_fence_collect_locked(struct hvgr_cq_ctx * const cq_ctx,
	struct list_head * const done_list, bool force_all, int err)
{
	struct hvgr_cq_resv_fence *rf = NULL;
	struct hvgr_cq_resv_fence *tmp = NULL;
	uint32_t get_idx = 0;

	if (unlikely(cq_ctx == NULL || done_list == NULL ||
		cq_ctx->resv_fence_list.next == NULL))
		return;

	if (list_empty(&cq_ctx->resv_fence_list))
		return;

	if (cq_ctx->sw_wr_ctx != NULL)
		get_idx = cq_ctx->sw_wr_ctx->queue_get_index;
	else
		force_all = true;

	list_for_each_entry_safe(rf, tmp, &cq_ctx->resv_fence_list, node) {
		if (!force_all && !hvgr_cq_ring_index_reached(get_idx, rf->submit_put_index))
			continue;

		list_del_init(&rf->active_node);
		list_move_tail(&rf->node, done_list);
		spin_lock(&hvgr_cq_resv_fence_lock);
		rf->cq_ctx = NULL;
		if (err != 0)
			dma_fence_set_error(&rf->base, err);
		spin_unlock(&hvgr_cq_resv_fence_lock);
	}
}

static void hvgr_cq_resv_fence_watchdog_fn(struct work_struct *work)
{
	struct hvgr_cq_dev * const gcqctx =
		container_of(work, struct hvgr_cq_dev, resv_fence_watchdog.work);
	struct hvgr_device * const gdev =
		container_of(gcqctx, struct hvgr_device, cq_dev);
	struct hvgr_cq_resv_fence *rf = NULL;
	struct hvgr_cq_resv_fence *tmp = NULL;
	unsigned long flags;
	bool has_timed_out = false;
	bool has_remaining = false;

	spin_lock_irqsave(&gcqctx->schedule_lock, flags);
	if (gcqctx->active_resv_fences.next != NULL) {
		list_for_each_entry_safe(rf, tmp, &gcqctx->active_resv_fences, active_node) {
			struct hvgr_cq_ctx *cq_ctx = rf->cq_ctx;
			int status = -1;
			uint32_t qid = 0;
			uint32_t chn = 0;
			pid_t tgid = -1;
			uint32_t cur_put = 0;
			uint32_t cur_get = 0;
			uint32_t target_put = rf->submit_put_index;

			if (!time_after_eq(jiffies, rf->expire_jiffies)) {
				has_remaining = true;
				continue;
			}

			if (cq_ctx != NULL) {
				status = (int)cq_ctx->status;
				qid = cq_ctx->queue_id;
				chn = cq_ctx->channel_id;
				if (cq_ctx->ctx != NULL)
					tgid = cq_ctx->ctx->tgid;
				if (cq_ctx->sw_wr_ctx != NULL) {
					cur_put = cq_ctx->sw_wr_ctx->queue_put_index;
					cur_get = cq_ctx->sw_wr_ctx->queue_get_index;
				}
			}

			list_del_init(&rf->active_node);
			list_move_tail(&rf->node, &gcqctx->completed_resv_fences);
			spin_lock(&hvgr_cq_resv_fence_lock);
			rf->cq_ctx = NULL;
			dma_fence_set_error(&rf->base, -ETIMEDOUT);
			spin_unlock(&hvgr_cq_resv_fence_lock);

			dev_warn_ratelimited(gdev->dev,
				"hvgr resv_fence timeout (>%ums): tgid=%d qid=%u chn=%u status=%d target_put=%u cur_put=%u cur_get=%u\n",
				HVGR_CQ_RESV_FENCE_TIMEOUT_MS,
				(int)tgid, qid, chn, status, target_put, cur_put, cur_get);
			has_timed_out = true;
		}
		if (!list_empty(&gcqctx->active_resv_fences))
			has_remaining = true;
	}
	spin_unlock_irqrestore(&gcqctx->schedule_lock, flags);

	if (has_timed_out)
		hvgr_cq_resv_fence_flush_completed(gdev);

	if (has_remaining)
		schedule_delayed_work(&gcqctx->resv_fence_watchdog,
			msecs_to_jiffies(HVGR_CQ_RESV_FENCE_WATCHDOG_MS));
}

void hvgr_cq_resv_fence_init(struct hvgr_device * const gdev)
{
	struct hvgr_cq_dev * const gcqctx = &gdev->cq_dev;

	INIT_LIST_HEAD(&gcqctx->completed_resv_fences);
	INIT_LIST_HEAD(&gcqctx->active_resv_fences);
	INIT_DELAYED_WORK(&gcqctx->resv_fence_watchdog, hvgr_cq_resv_fence_watchdog_fn);
}

void hvgr_cq_resv_fence_term(struct hvgr_device * const gdev)
{
	struct hvgr_cq_dev * const gcqctx = &gdev->cq_dev;
	struct hvgr_cq_resv_fence *rf = NULL;
	struct hvgr_cq_resv_fence *tmp = NULL;
	unsigned long flags;

	cancel_delayed_work_sync(&gcqctx->resv_fence_watchdog);

	spin_lock_irqsave(&gcqctx->schedule_lock, flags);
	if (gcqctx->active_resv_fences.next != NULL) {
		list_for_each_entry_safe(rf, tmp, &gcqctx->active_resv_fences, active_node) {
			list_del_init(&rf->active_node);
			list_move_tail(&rf->node, &gcqctx->completed_resv_fences);
			spin_lock(&hvgr_cq_resv_fence_lock);
			rf->cq_ctx = NULL;
			dma_fence_set_error(&rf->base, -ECANCELED);
			spin_unlock(&hvgr_cq_resv_fence_lock);
		}
	}
	spin_unlock_irqrestore(&gcqctx->schedule_lock, flags);

	hvgr_cq_resv_fence_flush_completed(gdev);
}

void hvgr_cq_resv_fence_flush_completed(struct hvgr_device * const gdev)
{
	struct hvgr_cq_dev * const gcqctx = &gdev->cq_dev;
	LIST_HEAD(done_list);
	struct hvgr_cq_resv_fence *rf = NULL;
	struct hvgr_cq_resv_fence *tmp = NULL;
	unsigned long flags;

	spin_lock_irqsave(&gcqctx->schedule_lock, flags);
	if (gcqctx->completed_resv_fences.next != NULL &&
		!list_empty(&gcqctx->completed_resv_fences))
		list_splice_tail_init(&gcqctx->completed_resv_fences, &done_list);
	spin_unlock_irqrestore(&gcqctx->schedule_lock, flags);

	list_for_each_entry_safe(rf, tmp, &done_list, node) {
		list_del_init(&rf->node);
		dma_fence_signal(&rf->base);
		dma_fence_put(&rf->base);
	}
}

static struct dma_fence *hvgr_cq_get_or_create_resv_fence_locked(
	struct hvgr_ctx * const ctx, struct hvgr_cq_ctx * const cq_ctx)
{
	struct hvgr_cq_resv_fence *rf = NULL;
	uint32_t put_idx = cq_ctx->sw_wr_ctx->queue_put_index;
	uint32_t seqno;

	if (!list_empty(&cq_ctx->resv_fence_list)) {
		rf = list_last_entry(&cq_ctx->resv_fence_list,
			struct hvgr_cq_resv_fence, node);
		if (rf->submit_put_index == put_idx)
			return dma_fence_get(&rf->base);
	}

	rf = kzalloc(sizeof(*rf), GFP_ATOMIC);
	if (rf == NULL)
		return NULL;

	INIT_LIST_HEAD(&rf->node);
	INIT_LIST_HEAD(&rf->active_node);
	rf->cq_ctx = cq_ctx;
	rf->submit_put_index = put_idx;
	rf->expire_jiffies = jiffies + msecs_to_jiffies(HVGR_CQ_RESV_FENCE_TIMEOUT_MS);
	seqno = (uint32_t)atomic_inc_return(&ctx->ctx_cq.dma_fence_seqno);
	dma_fence_init(&rf->base, &hvgr_cq_resv_fence_ops,
		&hvgr_cq_resv_fence_lock, ctx->ctx_cq.dma_fence_ctx, seqno);

	/* One ref held by resv_fence_list, one ref returned to caller */
	dma_fence_get(&rf->base);
	list_add_tail(&rf->node, &cq_ctx->resv_fence_list);
	list_add_tail(&rf->active_node, &ctx->gdev->cq_dev.active_resv_fences);
	schedule_delayed_work(&ctx->gdev->cq_dev.resv_fence_watchdog,
		msecs_to_jiffies(HVGR_CQ_RESV_FENCE_WATCHDOG_MS));
	return &rf->base;
}

static void hvgr_cq_attach_fence_to_dmabuf(int dmabuf_fd, struct dma_fence *fence,
	bool is_write)
{
	struct dma_buf *dmabuf = dma_buf_get(dmabuf_fd);
	int ret;

	if (IS_ERR_OR_NULL(dmabuf))
		return;

	dma_resv_lock(dmabuf->resv, NULL);
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 19, 0)
	ret = dma_resv_reserve_fences(dmabuf->resv, 1);
	if (ret == 0)
		dma_resv_add_fence(dmabuf->resv, fence,
			is_write ? DMA_RESV_USAGE_WRITE : DMA_RESV_USAGE_READ);
#else
	if (is_write) {
		dma_resv_add_excl_fence(dmabuf->resv, fence);
	} else {
		ret = dma_resv_reserve_shared(dmabuf->resv, 1);
		if (ret == 0)
			dma_resv_add_shared_fence(dmabuf->resv, fence);
	}
#endif
	dma_resv_unlock(dmabuf->resv);
	dma_buf_put(dmabuf);
}

long hvgr_ioctl_export_cq_sync_fd(struct hvgr_ctx * const ctx,
	union hvgr_ioctl_para_export_cq_sync_fd * const para)
{
	struct hvgr_cq_dev *gcqctx = NULL;
	struct dma_fence *active_fences[CQ_QUEUE_NUM_PER_CTX];
	struct dma_fence *out_fence = NULL;
	struct sync_file *sync_file = NULL;
	uint32_t in_flags;
	int32_t dmabuf_fd;
	uint64_t wait_seq;
	uint32_t idx;
	uint32_t n_fences = 0;
	unsigned long irq_flags;
	int fd = -1;

	if (unlikely(ctx == NULL || para == NULL))
		return -EINVAL;

	in_flags = para->in.flags;
	dmabuf_fd = para->in.dmabuf_fd;
	wait_seq = para->in.wait_seq;

	para->out.sync_fd = -1;
	para->out.reserved = 0;

	if ((in_flags & HVGR_CQ_SYNC_FLAG_QUERY_SEQ_ONLY) != 0) {
		para->out.submit_seq = (uint64_t)atomic64_read(&ctx->ctx_cq.submit_seq);
		return 0;
	}

	if ((in_flags & HVGR_CQ_SYNC_FLAG_WAIT_SUBMIT) != 0) {
		(void)wait_event_interruptible_timeout(ctx->ctx_cq.submit_wq,
			(uint64_t)atomic64_read(&ctx->ctx_cq.submit_seq) != wait_seq,
			msecs_to_jiffies(5));
	}

	gcqctx = &ctx->gdev->cq_dev;
	mutex_lock(&ctx->ctx_lock);
	spin_lock_irqsave(&gcqctx->schedule_lock, irq_flags);

	for (idx = 0; idx < ARRAY_SIZE(ctx->ctx_cq.cq_ctx); idx++) {
		struct hvgr_cq_ctx *cq_ctx = &ctx->ctx_cq.cq_ctx[idx];
		bool busy;

		if (cq_ctx->sw_wr_ctx == NULL)
			continue;

		busy = (cq_ctx->status == CQ_STATUS_RUNNING) ||
			(cq_ctx->status == CQ_STATUS_PENDING) ||
			(cq_ctx->status == CQ_STATUS_STOPPING) ||
			(cq_ctx->status == CQ_STATUS_STOPPED);
		if (!busy)
			continue;

		active_fences[n_fences] = hvgr_cq_get_or_create_resv_fence_locked(ctx, cq_ctx);
		if (active_fences[n_fences] != NULL)
			n_fences++;
	}

	para->out.submit_seq = (uint64_t)atomic64_read(&ctx->ctx_cq.submit_seq);
	spin_unlock_irqrestore(&gcqctx->schedule_lock, irq_flags);
	mutex_unlock(&ctx->ctx_lock);

	if (n_fences == 0) {
		out_fence = dma_fence_get_stub();
	} else if (n_fences == 1) {
		out_fence = active_fences[0];
	} else {
		struct dma_fence **arr = kmemdup(active_fences,
			sizeof(*arr) * n_fences, GFP_KERNEL);
		struct dma_fence_array *dfa = NULL;

		if (arr != NULL) {
			uint32_t seqno = (uint32_t)atomic_inc_return(&ctx->ctx_cq.dma_fence_seqno);

			dfa = dma_fence_array_create(n_fences, arr,
				ctx->ctx_cq.dma_fence_ctx, seqno, false);
		}
		if (dfa != NULL) {
			out_fence = &dfa->base;
		} else {
			kfree(arr);
			for (idx = 0; idx < n_fences; idx++)
				dma_fence_put(active_fences[idx]);
			return -ENOMEM;
		}
	}

	if (dmabuf_fd >= 0 &&
		(in_flags & (HVGR_CQ_SYNC_FLAG_DMABUF_WRITE | HVGR_CQ_SYNC_FLAG_DMABUF_READ)) != 0) {
		hvgr_cq_attach_fence_to_dmabuf(dmabuf_fd, out_fence,
			(in_flags & HVGR_CQ_SYNC_FLAG_DMABUF_WRITE) != 0);
	}

	sync_file = sync_file_create(out_fence);
	dma_fence_put(out_fence);
	if (sync_file == NULL)
		return -ENOMEM;

	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0) {
		fput(sync_file->file);
		return fd;
	}

	fd_install((unsigned int)fd, sync_file->file);
	para->out.sync_fd = fd;
	return 0;
}

long hvgr_ioctl_sched(struct hvgr_ctx * const ctx,
	unsigned int cmd, unsigned long arg)
{
	long ret = -1;

	switch (cmd) {
	case HVGR_IOCTL_ALLOC_CQ:
		hvgr_ioctl_handle_wr(ctx, HVGR_IOCTL_ALLOC_CQ,
			hvgr_ioctl_alloc_cq, arg, union hvgr_ioctl_para_alloc_cq);
		break;
	case HVGR_IOCTL_FREE_CQ:
		hvgr_ioctl_handle_w(ctx, HVGR_IOCTL_FREE_CQ,
			hvgr_ioctl_free_cq, arg, union hvgr_ioctl_para_free_cq);
		break;
	case HVGR_IOCTL_SUBMIT_CQ:
		hvgr_ioctl_handle_w(ctx, HVGR_IOCTL_SUBMIT_CQ,
			hvgr_ioctl_submit_cq, arg, union hvgr_ioctl_para_submit_cq);
		break;
	case HVGR_IOCTL_ALLOC_SEMP:
		hvgr_ioctl_handle_wr(ctx, HVGR_IOCTL_CMD_ALLOC_SEMP,
			hvgr_ioctl_alloc_semp, arg, union hvgr_ioctl_para_alloc_semp);
		break;
	case HVGR_IOCTL_FREE_SEMP:
		hvgr_ioctl_handle_w(ctx, HVGR_IOCTL_CMD_FREE_SEMP,
			hvgr_ioctl_free_semp, arg, union hvgr_ioctl_para_free_semp);
	case HVGR_IOCTL_CQ_CLEAR_ERR:
		hvgr_ioctl_handle_w(ctx, HVGR_IOCTL_CQ_CLEAR_ERR,
			hvgr_ioctl_cq_clear_err, arg, union hvgr_ioctl_cq_clear_err);
		break;
#ifdef CONFIG_DFX_DEBUG_FS
	case HVGR_IOCTL_CQ_RECORD_TOKEN:
		hvgr_ioctl_handle_w(ctx, HVGR_IOCTL_CQ_RECORD_TOKEN,
			hvgr_ioctl_cq_record_token, arg, union hvgr_ioctl_cq_record_token);
		break;
#endif
	case HVGR_IOCTL_INIT_ENTRY_ADDR:
		hvgr_ioctl_handle_w(ctx, HVGR_IOCTL_INIT_ENTRY_ADDR,
			hvgr_ioctl_init_entry_addr, arg, union hvgr_ioctl_para_init_entry_addr);
		break;
#if defined(HVGR_SUPPORT_SPEC_LOW) && HVGR_SUPPORT_SPEC_LOW != 0
	case HVGR_IOCTL_MOD_QUEUE_PRIV:
		hvgr_ioctl_handle_w(ctx, HVGR_IOCTL_MOD_QUEUE_PRIV,
			hvgr_ioctl_mod_queue_priv, arg, union hvgr_ioctl_para_mod_queue_priv);
		break;
#endif
	case HVGR_IOCTL_EXPORT_CQ_SYNC_FD:
		hvgr_ioctl_handle_wr(ctx, HVGR_IOCTL_EXPORT_CQ_SYNC_FD,
			hvgr_ioctl_export_cq_sync_fd, arg,
			union hvgr_ioctl_para_export_cq_sync_fd);
		break;
	default:
		dev_emerg(ctx->gdev->dev, "Sch ioctl cmd %x is INVALID.", cmd);
		break;
	}

exit:
	return ret;
}

long hvgr_ioctl_sch(struct hvgr_ctx * const ctx,
	unsigned int cmd, unsigned long arg)
{
	uint32_t cmd_submod;

	cmd_submod = _IOC_NR(cmd) >> HVGR_IOCTL_SCH_SUB_MODULE_SPLIT;

	switch (cmd_submod) {
	case SUB_MODULE_GPUJOB:
		return hvgr_ioctl_sched(ctx, cmd, arg);
	case SUB_MODULE_SOFTJOB:
		return hvgr_ioctl_softjob(ctx,cmd, arg);
	default:
		dev_emerg(ctx->gdev->dev, "Sch ioctl cmd %x is INVALID.", cmd);
		break;
	};

	return -EINVAL;
}

static struct hvgr_sch_backend_ops g_sch_backend_ops = {
	.init = hvgr_cq_dev_init,
	.term = hvgr_cq_dev_term,
	.ctx_create = hvgr_cq_ctx_init,
	.ctx_destroy = hvgr_cq_ctx_term,
	.cmd_dispatch = hvgr_ioctl_sch,
	.suspend = hvgr_cq_suspend,
	.resume = hvgr_cq_resume,
	.start = hvgr_cq_schedule_channel_all,
	.stop = hvgr_cq_schedule_stop_submit,
	.ctx_stop = hvgr_cq_unsubmit_all_queue,
	.reset = hvgr_cq_schedule_reset,
	.set_mode = hvgr_cq_enable,
	.intr_switch = hvgr_cq_intr_switch,
};

struct hvgr_sch_backend_ops *hvgr_sched_get_ops(void)
{
	return &g_sch_backend_ops;
}
