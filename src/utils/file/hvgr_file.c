// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal Linux 6.18-compatible stubs for DFX debug-bus file helpers
 * (unused when CONFIG_HVGR_DFX_DEBUG_BUS_DUMP / MNTN are disabled).
 */
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/types.h>
#include "hvgr_file.h"

int hvgr_file_delete_file(const char *file)
{
	(void)file;
	return -EOPNOTSUPP;
}

unsigned long long hvgr_file_get_free_space(const char *dir)
{
	(void)dir;
	return 0;
}

int hvgr_file_get_file_num(const char *dir, const char *file_prefix)
{
	(void)dir;
	(void)file_prefix;
	return 0;
}

bool hvgr_file_make_dir(const char *dir, umode_t mode)
{
	(void)dir;
	(void)mode;
	return false;
}

bool hvgr_file_write_to_file(struct file *data_file, char *buffer,
			     size_t buf_len, loff_t *pos)
{
	ssize_t ret;

	if (!data_file || !buffer || !pos)
		return false;
	ret = kernel_write(data_file, buffer, buf_len, pos);
	return ret == (ssize_t)buf_len;
}
