// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2026 charlotte-linux contributors
 *
 * HiSilicon Kirin 9000C ("charlotte") Maleoon 910 GPU devfreq driver.
 *
 * Scales Maleoon 910 dynamically across its 13 stock W515x OPPs
 * (279 MHz .. 750 MHz) using the LPMCU hardware-vote block at 0xe9f40000
 * (result_reg = 0xedc, vote-src-1 = 0xe00, wr_mask = 0x8000, rd_mask = 0x7fff),
 * fed by hvgr's built-in busy/idle utilisation accounting.
 */

#include <linux/devfreq.h>
#include <linux/devfreq_cooling.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/pm_opp.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/thermal.h>

#include "hvgr_defs.h"
#include "hvgr_dm_api.h"
#include "hvgr_log_api.h"
#include "hvgr_pm_dvfs.h"

#define CHARLOTTE_GPU_HW_VOTE_PHYS	0xe9f40000UL
#define CHARLOTTE_GPU_HW_VOTE_SIZE	0x1000UL
#define CHARLOTTE_GPU_RESULT_OFF	0xedcU
#define CHARLOTTE_GPU_RESULT_MASK	0xfffffU
#define CHARLOTTE_GPU_VOTE1_OFF		0xe00U
#define CHARLOTTE_GPU_VOTE1_MASK	0x7fffU
#define CHARLOTTE_GPU_VOTE1_WR_MASK	0x8000U

#define CHARLOTTE_GPU_POLLING_MS	10U
#define CHARLOTTE_GPU_UPTHRESHOLD	20U
#define CHARLOTTE_GPU_DOWNDIFF		8U
#define CHARLOTTE_GPU_DEFAULT_MIN_MHZ	430U
#define CHARLOTTE_GPU_DEFAULT_HOLD_MS	300U
#define CHARLOTTE_GPU_DOWN_MAX_STEPS	2U

static unsigned int gpu_min_mhz = CHARLOTTE_GPU_DEFAULT_MIN_MHZ;
module_param(gpu_min_mhz, uint, 0644);
MODULE_PARM_DESC(gpu_min_mhz, "Default minimum GPU frequency in MHz (279-750, default 430)");

static unsigned int gpu_hold_ms = CHARLOTTE_GPU_DEFAULT_HOLD_MS;
module_param(gpu_hold_ms, uint, 0644);
MODULE_PARM_DESC(gpu_hold_ms, "Hold time in ms before stepping down from a boosted GPU frequency (default 300)");

struct charlotte_gpu_opp {
	unsigned long freq_hz;
	unsigned long u_volt;
};

/* Exact 13-level W515x Maleoon 910 OPP table from stock 5.10 live DTB */
static const struct charlotte_gpu_opp charlotte_gpu_opps[] = {
	{ 279000000UL, 550000UL }, /* opp0  (0x10a133c0) */
	{ 308000000UL, 550000UL }, /* opp1  (0x125bb500) */
	{ 371000000UL, 600000UL }, /* opp2  (0x161d02c0) */
	{ 430000000UL, 600000UL }, /* opp3  (0x19a14780) */
	{ 474000000UL, 700000UL }, /* opp4  (0x1c40aa80) */
	{ 530000000UL, 700000UL }, /* opp5  (0x1f972880) */
	{ 570000000UL, 700000UL }, /* opp6  (0x21f98280) */
	{ 601000000UL, 700000UL }, /* opp7  (0x23d28840) */
	{ 642000000UL, 750000UL }, /* opp8  (0x26442480) */
	{ 678000000UL, 750000UL }, /* opp9  (0x28697580) */
	{ 703000000UL, 750000UL }, /* opp10 (0x29e6edc0) */
	{ 725000000UL, 800000UL }, /* opp11 (0x2b369f40) */
	{ 750000000UL, 850000UL }, /* opp12 (0x2cb41780) */
};

struct charlotte_gpu_devfreq {
	struct hvgr_device *gdev;
	struct devfreq *df;
	struct thermal_cooling_device *cdev;
	void __iomem *hv_base;
	struct mutex lock;
	bool gpu_powered;
	unsigned long cur_freq_hz;
	u64 last_boost_ns;
	struct devfreq_simple_ondemand_data ondemand_data;
	struct devfreq_dev_profile profile;
};

static unsigned int charlotte_gpu_freq_to_idx(unsigned long freq_hz)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(charlotte_gpu_opps); i++) {
		if (charlotte_gpu_opps[i].freq_hz >= freq_hz)
			return i;
	}
	return ARRAY_SIZE(charlotte_gpu_opps) - 1;
}

static struct charlotte_gpu_devfreq *g_charlotte_df;

static unsigned long charlotte_gpu_hw_read_hz(struct charlotte_gpu_devfreq *cdf)
{
	u32 mhz;

	if (!cdf->hv_base || !cdf->gpu_powered)
		return cdf->cur_freq_hz;

	mhz = readl(cdf->hv_base + CHARLOTTE_GPU_RESULT_OFF) &
	      CHARLOTTE_GPU_RESULT_MASK;
	if (mhz >= 200 && mhz <= 1000)
		return (unsigned long)mhz * 1000000UL;

	return cdf->cur_freq_hz;
}

static void charlotte_gpu_hw_vote_hz(struct charlotte_gpu_devfreq *cdf,
				     unsigned long freq_hz)
{
	u32 mhz = (u32)(freq_hz / 1000000UL);

	if (!cdf->hv_base || !cdf->gpu_powered)
		return;

	if (mhz > CHARLOTTE_GPU_VOTE1_MASK)
		mhz = CHARLOTTE_GPU_VOTE1_MASK;

	writel(CHARLOTTE_GPU_VOTE1_WR_MASK | (mhz & CHARLOTTE_GPU_VOTE1_MASK),
	       cdf->hv_base + CHARLOTTE_GPU_VOTE1_OFF);
}

static int charlotte_gpu_devfreq_target(struct device *dev,
					unsigned long *freq, u32 flags)
{
	struct charlotte_gpu_devfreq *cdf = g_charlotte_df;
	struct dev_pm_opp *opp;
	unsigned long target_hz;

	if (!cdf || !freq)
		return -ENODEV;

	opp = devfreq_recommended_opp(dev, freq, flags);
	if (IS_ERR(opp))
		return PTR_ERR(opp);

	target_hz = dev_pm_opp_get_freq(opp);
	dev_pm_opp_put(opp);

	mutex_lock(&cdf->lock);
	{
		u64 now_ns = ktime_get_ns();
		unsigned int hold = READ_ONCE(gpu_hold_ms);

		if (target_hz >= cdf->cur_freq_hz) {
			if (target_hz > cdf->cur_freq_hz ||
			    target_hz >= charlotte_gpu_opps[ARRAY_SIZE(charlotte_gpu_opps) - 1].freq_hz)
				cdf->last_boost_ns = now_ns;
		} else {
			unsigned long qos_max_khz =
				(unsigned long)dev_pm_qos_read_value(dev, DEV_PM_QOS_MAX_FREQUENCY);
			unsigned long qos_max_hz =
				(qos_max_khz && qos_max_khz != PM_QOS_MAX_FREQUENCY_DEFAULT_VALUE) ?
				qos_max_khz * 1000UL : 0;

			if (qos_max_hz && cdf->cur_freq_hz > qos_max_hz) {
				/* Thermal/QoS ceiling always overrides boost hold */
				if (target_hz > qos_max_hz)
					target_hz = qos_max_hz;
			} else if (hold > 0 &&
				   now_ns - cdf->last_boost_ns < (u64)hold * NSEC_PER_MSEC) {
				target_hz = cdf->cur_freq_hz;
			} else {
				unsigned int cur_idx = charlotte_gpu_freq_to_idx(cdf->cur_freq_hz);
				unsigned int floor_idx = (cur_idx > CHARLOTTE_GPU_DOWN_MAX_STEPS) ?
					(cur_idx - CHARLOTTE_GPU_DOWN_MAX_STEPS) : 0;

				if (target_hz < charlotte_gpu_opps[floor_idx].freq_hz)
					target_hz = charlotte_gpu_opps[floor_idx].freq_hz;
			}
		}

		if (cdf->gpu_powered && target_hz != cdf->cur_freq_hz)
			charlotte_gpu_hw_vote_hz(cdf, target_hz);
		cdf->cur_freq_hz = target_hz;
		*freq = target_hz;
	}
	mutex_unlock(&cdf->lock);

	return 0;
}

static int charlotte_gpu_devfreq_get_cur_freq(struct device *dev,
					      unsigned long *freq)
{
	struct charlotte_gpu_devfreq *cdf = g_charlotte_df;

	if (!cdf || !freq)
		return -ENODEV;

	mutex_lock(&cdf->lock);
	*freq = charlotte_gpu_hw_read_hz(cdf);
	mutex_unlock(&cdf->lock);

	return 0;
}

static int charlotte_gpu_devfreq_get_dev_status(struct device *dev,
						struct devfreq_dev_status *stat)
{
	struct charlotte_gpu_devfreq *cdf = g_charlotte_df;
	struct hvgr_device *gdev;
	int util;

	if (!cdf || !cdf->gdev || !stat)
		return -ENODEV;

	gdev = cdf->gdev;
	hvgr_pm_get_dvfs_action(gdev);
	util = gdev->pm_dev.pm_dvfs.utilisation;
	if (util < 0)
		util = 0;
	if (util > 100)
		util = 100;

	mutex_lock(&cdf->lock);
	stat->current_frequency = charlotte_gpu_hw_read_hz(cdf);
	mutex_unlock(&cdf->lock);

	stat->busy_time = (unsigned long)util;
	stat->total_time = 100UL;

	return 0;
}

int hvgr_charlotte_devfreq_init(struct hvgr_device *gdev)
{
	struct charlotte_gpu_devfreq *cdf;
	unsigned int i;
	int ret;

	if (!gdev || !gdev->dev)
		return -EINVAL;

	if (g_charlotte_df)
		return 0;

	cdf = kzalloc(sizeof(*cdf), GFP_KERNEL);
	if (!cdf)
		return -ENOMEM;

	cdf->gdev = gdev;
	mutex_init(&cdf->lock);
	cdf->gpu_powered = true;
	cdf->hv_base = ioremap(CHARLOTTE_GPU_HW_VOTE_PHYS,
			       CHARLOTTE_GPU_HW_VOTE_SIZE);
	if (!cdf->hv_base) {
		dev_err(gdev->dev, "charlotte-gpufreq: ioremap 0x%lx failed\n",
			CHARLOTTE_GPU_HW_VOTE_PHYS);
		kfree(cdf);
		return -ENOMEM;
	}

	for (i = 0; i < ARRAY_SIZE(charlotte_gpu_opps); i++) {
		struct dev_pm_opp_data opp_data = {
			.freq = charlotte_gpu_opps[i].freq_hz,
			.u_volt = charlotte_gpu_opps[i].u_volt,
		};

		ret = dev_pm_opp_add_dynamic(gdev->dev, &opp_data);
		if (ret) {
			dev_err(gdev->dev,
				"charlotte-gpufreq: add OPP %lu Hz failed: %d\n",
				opp_data.freq, ret);
			goto err_opp;
		}
	}

	/* Start at top OPP (750 MHz) so boot/login animation runs at full speed */
	cdf->cur_freq_hz = charlotte_gpu_opps[ARRAY_SIZE(charlotte_gpu_opps) - 1].freq_hz;
	cdf->last_boost_ns = ktime_get_ns();
	charlotte_gpu_hw_vote_hz(cdf, cdf->cur_freq_hz);

	cdf->ondemand_data.upthreshold = CHARLOTTE_GPU_UPTHRESHOLD;
	cdf->ondemand_data.downdifferential = CHARLOTTE_GPU_DOWNDIFF;

	cdf->profile.initial_freq = cdf->cur_freq_hz;
	cdf->profile.polling_ms = CHARLOTTE_GPU_POLLING_MS;
	cdf->profile.timer = DEVFREQ_TIMER_DELAYED;
	cdf->profile.target = charlotte_gpu_devfreq_target;
	cdf->profile.get_dev_status = charlotte_gpu_devfreq_get_dev_status;
	cdf->profile.get_cur_freq = charlotte_gpu_devfreq_get_cur_freq;

	g_charlotte_df = cdf;

	/* Stop hvgr's standalone util_timer; devfreq polling drives hvgr_pm_get_dvfs_action() */
	hvgr_pm_cancel_timer(gdev);

	cdf->df = devfreq_add_device(gdev->dev, &cdf->profile,
				     DEVFREQ_GOV_SIMPLE_ONDEMAND,
				     &cdf->ondemand_data);
	if (IS_ERR(cdf->df)) {
		ret = PTR_ERR(cdf->df);
		dev_err(gdev->dev,
			"charlotte-gpufreq: devfreq_add_device failed: %d\n",
			ret);
		g_charlotte_df = NULL;
		hvgr_pm_start_timer(gdev);
		goto err_opp;
	}

	if (gpu_min_mhz > 279) {
		unsigned int min_mhz = min(gpu_min_mhz, 750U);

		(void)dev_pm_qos_update_request(&cdf->df->user_min_freq_req,
						min_mhz * 1000U);
	}

	if (IS_ENABLED(CONFIG_DEVFREQ_THERMAL) && gdev->dev->of_node) {
		cdf->cdev = of_devfreq_cooling_register(gdev->dev->of_node, cdf->df);
		if (IS_ERR(cdf->cdev)) {
			dev_warn(gdev->dev,
				 "charlotte-gpufreq: thermal cooling registration failed: %ld\n",
				 PTR_ERR(cdf->cdev));
			cdf->cdev = NULL;
		}
	}

	dev_info(gdev->dev,
		 "charlotte-gpufreq: Maleoon 910 devfreq active (%lu-%lu MHz, floor=%u MHz, cur=%lu MHz, poll=%ums, up=%u%%, hold=%ums)\n",
		 charlotte_gpu_opps[0].freq_hz / 1000000UL,
		 charlotte_gpu_opps[ARRAY_SIZE(charlotte_gpu_opps) - 1].freq_hz / 1000000UL,
		 gpu_min_mhz,
		 charlotte_gpu_hw_read_hz(cdf) / 1000000UL,
		 CHARLOTTE_GPU_POLLING_MS,
		 CHARLOTTE_GPU_UPTHRESHOLD,
		 gpu_hold_ms);

	return 0;

err_opp:
	dev_pm_opp_remove_all_dynamic(gdev->dev);
	iounmap(cdf->hv_base);
	kfree(cdf);
	return ret;
}

void hvgr_charlotte_devfreq_suspend(void)
{
	struct charlotte_gpu_devfreq *cdf = g_charlotte_df;

	if (!cdf)
		return;

	if (cdf->df)
		(void)devfreq_suspend_device(cdf->df);

	mutex_lock(&cdf->lock);
	cdf->gpu_powered = false;
	mutex_unlock(&cdf->lock);
}

void hvgr_charlotte_devfreq_resume(void)
{
	struct charlotte_gpu_devfreq *cdf = g_charlotte_df;

	if (!cdf)
		return;

	mutex_lock(&cdf->lock);
	cdf->gpu_powered = true;
	/* Wake from GPU power-down at full speed to avoid first-frame stutter */
	cdf->cur_freq_hz = charlotte_gpu_opps[ARRAY_SIZE(charlotte_gpu_opps) - 1].freq_hz;
	cdf->last_boost_ns = ktime_get_ns();
	charlotte_gpu_hw_vote_hz(cdf, cdf->cur_freq_hz);
	mutex_unlock(&cdf->lock);

	if (cdf->df)
		(void)devfreq_resume_device(cdf->df);
}

void hvgr_charlotte_devfreq_term(struct hvgr_device *gdev)
{
	struct charlotte_gpu_devfreq *cdf = g_charlotte_df;

	if (!cdf)
		return;

	g_charlotte_df = NULL;

	if (cdf->cdev) {
		devfreq_cooling_unregister(cdf->cdev);
		cdf->cdev = NULL;
	}

	if (cdf->df) {
		devfreq_remove_device(cdf->df);
		cdf->df = NULL;
	}

	mutex_lock(&cdf->lock);
	cdf->gpu_powered = false;
	if (cdf->hv_base) {
		iounmap(cdf->hv_base);
		cdf->hv_base = NULL;
	}
	mutex_unlock(&cdf->lock);

	if (gdev && gdev->dev)
		dev_pm_opp_remove_all_dynamic(gdev->dev);

	kfree(cdf);
}
