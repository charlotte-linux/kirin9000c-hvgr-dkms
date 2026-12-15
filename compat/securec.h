/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal Linux-kernel implementation of Huawei securec.h string/memory
 * bounds-checked helpers for out-of-tree Maleoon 910 (hvgr) builds.
 */
#ifndef _COMPAT_SECUREC_H_
#define _COMPAT_SECUREC_H_

#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/stdarg.h>

#ifndef EOK
#define EOK 0
#endif

typedef int errno_t;

static inline errno_t memcpy_s(void *dest, size_t destMax,
			       const void *src, size_t count)
{
	if (count == 0)
		return EOK;
	if (!dest || !src || count > destMax) {
		if (dest && destMax)
			memset(dest, 0, destMax);
		return -EINVAL;
	}
	memcpy(dest, src, count);
	return EOK;
}

static inline errno_t memmove_s(void *dest, size_t destMax,
				const void *src, size_t count)
{
	if (count == 0)
		return EOK;
	if (!dest || !src || count > destMax) {
		if (dest && destMax)
			memset(dest, 0, destMax);
		return -EINVAL;
	}
	memmove(dest, src, count);
	return EOK;
}

static inline errno_t memset_s(void *dest, size_t destMax,
			       int c, size_t count)
{
	if (!dest || count > destMax)
		return -EINVAL;
	if (count)
		memset(dest, c, count);
	return EOK;
}

static inline errno_t strcpy_s(char *strDest, size_t destMax,
			       const char *strSrc)
{
	size_t len;

	if (!strDest || !strSrc || destMax == 0)
		return -EINVAL;
	len = strnlen(strSrc, destMax);
	if (len >= destMax) {
		strDest[0] = '\0';
		return -ERANGE;
	}
	memcpy(strDest, strSrc, len + 1);
	return EOK;
}

static inline errno_t strncpy_s(char *strDest, size_t destMax,
				const char *strSrc, size_t count)
{
	size_t len;

	if (!strDest || !strSrc || destMax == 0)
		return -EINVAL;
	len = strnlen(strSrc, count);
	if (len >= destMax) {
		strDest[0] = '\0';
		return -ERANGE;
	}
	memcpy(strDest, strSrc, len);
	strDest[len] = '\0';
	return EOK;
}

static inline errno_t strcat_s(char *strDest, size_t destMax,
			       const char *strSrc)
{
	size_t dlen, slen;

	if (!strDest || !strSrc || destMax == 0)
		return -EINVAL;
	dlen = strnlen(strDest, destMax);
	if (dlen >= destMax)
		return -EINVAL;
	slen = strnlen(strSrc, destMax - dlen);
	if (dlen + slen >= destMax) {
		strDest[0] = '\0';
		return -ERANGE;
	}
	memcpy(strDest + dlen, strSrc, slen + 1);
	return EOK;
}

static inline errno_t strncat_s(char *strDest, size_t destMax,
				const char *strSrc, size_t count)
{
	size_t dlen, slen;

	if (!strDest || !strSrc || destMax == 0)
		return -EINVAL;
	dlen = strnlen(strDest, destMax);
	if (dlen >= destMax)
		return -EINVAL;
	slen = strnlen(strSrc, count);
	if (dlen + slen >= destMax) {
		strDest[0] = '\0';
		return -ERANGE;
	}
	memcpy(strDest + dlen, strSrc, slen);
	strDest[dlen + slen] = '\0';
	return EOK;
}

static inline int snprintf_s(char *strDest, size_t destMax, size_t count,
			     const char *format, ...)
{
	va_list args;
	size_t lim;
	int ret;

	if (!strDest || !format || destMax == 0)
		return -1;
	lim = (count + 1 < destMax) ? (count + 1) : destMax;
	va_start(args, format);
	ret = vsnprintf(strDest, lim, format, args);
	va_end(args);
	if (ret < 0 || (size_t)ret >= lim)
		return -1;
	return ret;
}

static inline int sprintf_s(char *strDest, size_t destMax,
			    const char *format, ...)
{
	va_list args;
	int ret;

	if (!strDest || !format || destMax == 0)
		return -1;
	va_start(args, format);
	ret = vsnprintf(strDest, destMax, format, args);
	va_end(args);
	if (ret < 0 || (size_t)ret >= destMax)
		return -1;
	return ret;
}

#endif /* _COMPAT_SECUREC_H_ */
