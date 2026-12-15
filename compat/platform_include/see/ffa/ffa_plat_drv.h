/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _COMPAT_FFA_PLAT_DRV_H_
#define _COMPAT_FFA_PLAT_DRV_H_

#include <linux/errno.h>
#include <linux/types.h>
#include <linux/firmware/charlotte-ffa.h>

#define FFA_LOCAL_BUFFER_MAX	4096
#define SHMEM_IN		0
#define SHMEM_OUT		1

struct ffa_send_direct_data {
	unsigned long data0;
	unsigned long data1;
	unsigned long data2;
	unsigned long data3;
	unsigned long data4;
};

static inline int ffa_platdrv_send_msg(struct ffa_send_direct_data *args)
{
	struct charlotte_ffa_data msg = {
		.data0 = args->data0,
		.data1 = args->data1,
		.data2 = args->data2,
		.data3 = args->data3,
		.data4 = args->data4,
	};
	int ret;

	ret = charlotte_ffa_send_direct(&msg);
	if (ret)
		return ret;
	args->data0 = msg.data0;
	args->data1 = msg.data1;
	args->data2 = msg.data2;
	args->data3 = msg.data3;
	args->data4 = msg.data4;
	return 0;
}

static inline int ffa_platdrv_send_msg_with_shmem(
	struct ffa_send_direct_data *args, void *buf, unsigned int dir)
{
	(void)args;
	(void)buf;
	(void)dir;
	return -EOPNOTSUPP;
}

#endif /* _COMPAT_FFA_PLAT_DRV_H_ */
