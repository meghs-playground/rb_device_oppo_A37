// SPDX-License-Identifier: BSD-3-Clause
#include <errno.h>

#include "zstd-decompress.h"

int zstd_decompress_file(const char *filename)
{
	(void)filename;
	errno = ENOTSUP;
	return -1;
}
