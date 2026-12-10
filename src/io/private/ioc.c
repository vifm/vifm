/* vifm
 * Copyright (C) 2016 xaizek.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "ioc.h"

#include <stddef.h> /* NULL */

#include "ioe.h"

int
io_cancelled(const io_args_t *args)
{
	return cancelled(&args->cancellation);
}

int
cancelled(const io_cancellation_t *info)
{
	return info->hook != NULL && info->hook(info->arg);
}

int
io_before_overwrite(io_args_t *args, const char path[])
{
	const io_overwrite_t *const overwrite = &args->overwrite;
	if(overwrite->hook == NULL ||
			overwrite->hook(overwrite->arg, path, &args->cancellation) == 0)
	{
		return 0;
	}

	(void)ioe_errlst_append(&args->result.errors, path, IO_ERR_UNKNOWN,
			"Failed to preserve file before overwriting it");
	return 1;
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 : */
