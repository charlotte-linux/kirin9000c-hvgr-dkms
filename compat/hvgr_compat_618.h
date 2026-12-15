/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _HVGR_COMPAT_618_H_
#define _HVGR_COMPAT_618_H_

#include <linux/version.h>
#include <linux/timer.h>
#include <linux/hrtimer.h>
#include <linux/mm.h>
#include <linux/sched/mm.h>
#include <linux/fdtable.h>

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 15, 0)
#ifndef del_timer
#define del_timer(t)		timer_delete(t)
#endif
#ifndef del_timer_sync
#define del_timer_sync(t)	timer_delete_sync(t)
#endif
#endif

#endif /* _HVGR_COMPAT_618_H_ */
