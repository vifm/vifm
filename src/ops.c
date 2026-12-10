/* vifm
 * Copyright (C) 2011 xaizek.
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

#include "ops.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>

#include "utils/utf8.h"
#endif

#include <sys/stat.h> /* gid_t uid_t */

#include <assert.h> /* assert() */
#include <stddef.h> /* NULL size_t */
#include <stdio.h> /* snprintf() */
#include <stdlib.h> /* calloc() free() */
#include <string.h> /* strdup() */

#include "cfg/config.h"
#include "compat/fs_limits.h"
#include "compat/os.h"
#include "compat/reallocarray.h"
#include "io/ioeta.h"
#include "io/iop.h"
#include "io/ior.h"
#include "lua/vlua.h"
#include "modes/dialogs/msg_dialog.h"
#include "ui/cancellation.h"
#include "utils/cancellation.h"
#include "utils/fs.h"
#include "utils/log.h"
#include "utils/macros.h"
#include "utils/path.h"
#include "utils/str.h"
#include "utils/string_array.h"
#include "utils/utils.h"
#include "background.h"
#include "bmarks.h"
#include "status.h"
#include "trash.h"

#ifdef SUPPORT_NO_CLOBBER
#define NO_CLOBBER "-n"
#else
#define NO_CLOBBER ""
#endif

/* Enable O(1) file cloning if it's available in installed version of
 * coreutils. */
#ifdef SUPPORT_REFLINK_AUTO
#define REFLINK_AUTO "--reflink=auto"
#else
#define REFLINK_AUTO ""
#endif

#define PRESERVE_FLAGS "-p"

/* Types of conflict resolution actions to perform. */
typedef enum
{
	CA_FAIL,      /* Fail with an error. */
	CA_OVERWRITE, /* Overwrite existing files. */
	CA_APPEND,    /* Append the rest of source file to destination file. */
}
ConflictAction;

/* State of moving files that are being overwritten to trash. */
typedef struct
{
	ops_t *ops;        /* Operation that overwrites files (can be NULL). */
	strlist_t paths;   /* Original paths of trashed files. */
	strlist_t trashed; /* Paths of trashed files inside trash. */
}
trashing_t;

/* Type of function that implements single operation. */
typedef OpsResult (*op_func)(ops_t *ops, void *data, const char src[],
		const char dst[]);

static OpsResult op_none(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_remove(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_removesl(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_copy(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_copyf(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_copya(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_cp(ops_t *ops, void *data, const char src[],
		const char dst[], ConflictAction conflict_action);
static OpsResult cp_internal(ops_t *ops, void *data, const char src[],
		const char dst[], ConflictAction conflict_action, trashing_t *trashing);
static OpsResult op_move(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_movef(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_movea(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_mv(ops_t *ops, void *data, const char src[],
		const char dst[], ConflictAction conflict_action);
static OpsResult mv_internal(ops_t *ops, void *data, const char src[],
		const char dst[], ConflictAction conflict_action, trashing_t *trashing);
static IoCrs ca_to_crs(ConflictAction conflict_action);
static int trash_cmd_conflicts(trashing_t *trashing, const char src[],
		const char dst[], int deep);
static int trash_conflicts(trashing_t *trashing, const char src[],
		const char dst[], int deep);
static int trash_hook(void *arg, const char path[],
		const io_cancellation_t *cancellation);
static int trashing_add(trashing_t *trashing, const char path[]);
static void trashing_remember(trashing_t *trashing, const char path[],
		char trashed[]);
static void trashing_finish(trashing_t *trashing);
static char * gen_trash_path(const char path[]);
static char * trash_nested(ops_t *ops, const char path[],
		const io_cancellation_t *cancellation);
static OpsResult op_chown(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_chgrp(ops_t *ops, void *data, const char src[],
		const char dst[]);
#ifndef _WIN32
static OpsResult op_chmod(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_chmodr(ops_t *ops, void *data, const char src[],
		const char dst[]);
#else
static OpsResult op_addattr(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_subattr(ops_t *ops, void *data, const char src[],
		const char dst[]);
#endif
static OpsResult op_symlink(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_mkdir(ops_t *ops, void *data, const char src[],
		const char dst[]);
static DataFlags data_flags(void *data);
static OpsResult op_rmdir(ops_t *ops, void *data, const char src[],
		const char dst[]);
static OpsResult op_mkfile(ops_t *ops, void *data, const char src[],
		const char dst[]);
static int ops_uses_syscalls(const ops_t *ops);
static ShellType ops_shell_type(const ops_t *ops);
static OpsResult exec_io_op(ops_t *ops, IoRes (*func)(io_args_t *),
		io_args_t *args, int cancellable);
static int confirm_overwrite(io_args_t *args, const char src[],
		const char dst[]);
static char * pretty_dir_path(const char path[]);
static IoErrCbResult dispatch_error(io_args_t *args, const ioe_err_t *err);
static char prompt_user(const io_args_t *args, const char title[],
		const char msg[], const response_variant variants[]);
static int ui_cancellation_hook(void *arg);
#ifndef _WIN32
static OpsResult run_operation_command(ops_t *ops, char cmd[], int cancellable);
#endif
static int ops_runs_in_bg(const ops_t *ops);
static int bg_cancellation_hook(void *arg);
static OpsResult result_from_code(int exit_code);

/* List of functions that implement operations. */
static op_func op_funcs[] = {
	[OP_NONE]     = &op_none,
	[OP_USR]      = &op_none,
	[OP_REMOVE]   = &op_remove,
	[OP_REMOVESL] = &op_removesl,
	[OP_COPY]     = &op_copy,
	[OP_COPYF]    = &op_copyf,
	[OP_COPYA]    = &op_copya,
	[OP_MOVE]     = &op_move,
	[OP_MOVEF]    = &op_movef,
	[OP_MOVEA]    = &op_movea,
	[OP_MOVETMP1] = &op_move,
	[OP_MOVETMP2] = &op_move,
	[OP_MOVETMP3] = &op_move,
	[OP_MOVETMP4] = &op_move,
	[OP_CHOWN]    = &op_chown,
	[OP_CHGRP]    = &op_chgrp,
#ifndef _WIN32
	[OP_CHMOD]    = &op_chmod,
	[OP_CHMODR]   = &op_chmodr,
#else
	[OP_ADDATTR]  = &op_addattr,
	[OP_SUBATTR]  = &op_subattr,
#endif
	[OP_SYMLINK]  = &op_symlink,
	[OP_SYMLINK2] = &op_symlink,
	[OP_MKDIR]    = &op_mkdir,
	[OP_RMDIR]    = &op_rmdir,
	[OP_MKFILE]   = &op_mkfile,
};
ARRAY_GUARD(op_funcs, OP_COUNT);

/* Operation that is processed at the moment. */
static ops_t *curr_ops;

ops_t *
ops_alloc(OPS main_op, int bg, const char descr[], const char base_dir[],
		const char target_dir[], ops_choice_func choose, ops_confirm_func confirm)
{
	ops_t *const ops = calloc(1, sizeof(*ops));

	ops->main_op = main_op;
	ops->descr = descr;
	ops->bg = bg;

	update_string(&ops->slow_fs_list, cfg.slow_fs_list);
	update_string(&ops->delete_prg, cfg.delete_prg);
	ops->use_system_calls = cfg.use_system_calls;
	ops->fast_file_cloning = cfg.fast_file_cloning;
	ops->data_sync = cfg.data_sync;
	ops->trash_on_overwrite = (cfg.use_trash && cfg.trash_on_overwrite);
	ops->shell_type = curr_stats.shell_type;

	ops->choose = choose;
	ops->confirm = confirm;

	ops->base_dir = strdup(base_dir);
	ops->target_dir = strdup(target_dir);

	return ops;
}

const char *
ops_describe(const ops_t *ops)
{
	return ops->descr;
}

void
ops_enqueue(ops_t *ops, const char src[], const char dst[], int deep)
{
	++ops->total;

	if(ops->estim == NULL)
	{
		return;
	}

	/* Check once and cache result, it should be the same for each invocation. */
	if(ops->estim->total_items == 0)
	{
		switch(ops->main_op)
		{
			case OP_MOVE:
			case OP_MOVEF:
			case OP_MOVETMP1:
			case OP_MOVETMP2:
			case OP_MOVETMP3:
			case OP_MOVETMP4:
				if(dst != NULL && are_on_the_same_fs(src, dst))
				{
					/* Moving files/directories inside file system is cheap operation on
					 * top level items, no need to recur below. */
					ops->shallow_eta = 1;
				}
				break;

			case OP_SYMLINK:
			case OP_SYMLINK2:
				/* No need for recursive traversal if we're going to create symbolic
				 * links. */
				ops->shallow_eta = 1;
				break;

			default:
				/* No optimizations for other operations. */
				break;
		}

		if(is_on_slow_fs(src, ops->slow_fs_list))
		{
			ops->shallow_eta = 1;
		}
	}

	ioeta_calculate(ops->estim, src, ops->shallow_eta, deep);
}

void
ops_advance(ops_t *ops, int succeeded)
{
	++ops->current;
	assert(ops->current <= ops->total && "Current and total are out of sync.");

	if(succeeded)
	{
		++ops->succeeded;
	}
}

void
ops_free(ops_t *ops)
{
	if(ops == NULL)
	{
		return;
	}

	ioeta_free(ops->estim);
	free(ops->errors);
	free(ops->slow_fs_list);
	free(ops->delete_prg);
	free(ops->base_dir);
	free(ops->target_dir);
	free(ops);
}

void *
ops_flags(DataFlags flags)
{
	if(flags == DF_NONE)
	{
		return NULL;
	}
	return (void *)(uintptr_t)flags;
}

OpsResult
perform_operation(OPS op, ops_t *ops, void *data, const char src[],
		const char dst[])
{
	if(ops_runs_in_bg(ops))
	{
		/* Not reporting events from background jobs. */
		return op_funcs[op](ops, data, src, dst);
	}

	int dir = 0;
	if(ONE_OF(op, OP_MKDIR, OP_RMDIR))
	{
		dir = 1;
	}
	else if(!ONE_OF(op, OP_NONE, OP_USR, OP_MKFILE, OP_SYMLINK, OP_SYMLINK2))
	{
		dir = is_dir(src);
	}

	OpsResult status = op_funcs[op](ops, data, src, dst);
	if(status == OPS_SUCCEEDED)
	{
		vlua_events_app_fsop(curr_stats.vlua, op, src, dst, data, dir);
	}
	return status;
}

static OpsResult
op_none(ops_t *ops, void *data, const char src[], const char dst[])
{
	return OPS_SUCCEEDED;
}

static OpsResult
op_remove(ops_t *ops, void *data, const char src[], const char dst[])
{
	if((ops == NULL || !ops->bg) && cfg_confirm_delete(0) &&
			!curr_stats.confirmed)
	{
		ops_confirm_func confirm = (ops != NULL ? ops->confirm : &prompt_msg);

		char *msg = format_str("Are you sure?  "
				"At least the following path is about to be deleted:\n \n%s\n \n"
				"To see all paths on undoing an operation use :undolist! command.",
				replace_home_part(src));
		curr_stats.confirmed = confirm("Permanent deletion", msg);
		free(msg);
		if(!curr_stats.confirmed)
			return OPS_SKIPPED;
	}

	return op_removesl(ops, data, src, dst);
}

static OpsResult
op_removesl(ops_t *ops, void *data, const char src[], const char dst[])
{
	const int cancellable = ((data_flags(data) & DF_NO_CANCEL) == 0);

	const char *const delete_prg = (ops == NULL)
	                             ? cfg.delete_prg
	                             : ops->delete_prg;
	if(!is_null_or_empty(delete_prg))
	{
#ifndef _WIN32
		char *escaped;
		char cmd[2*PATH_MAX + 1];

		escaped = shell_arg_escape(src, ops_shell_type(ops));
		if(escaped == NULL)
		{
			return OPS_FAILED;
		}

		snprintf(cmd, sizeof(cmd), "%s %s", delete_prg, escaped);
		free(escaped);

		LOG_INFO_MSG("Running trash command: \"%s\"", cmd);
		return run_operation_command(ops, cmd, cancellable);
#else
		char *src_copy = strdup(src);
		internal_to_system_slashes(src_copy);

		char *escaped_src = shell_arg_escape(src_copy, ST_CMD);
		free(src_copy);

		char cmd[PATH_MAX*2 + 1];
		snprintf(cmd, sizeof(cmd), "%s %s", delete_prg, escaped_src);
		free(escaped_src);

		return result_from_code(os_system(cmd));
#endif
	}

	if(!ops_uses_syscalls(ops))
	{
#ifndef _WIN32
		char *escaped;
		char cmd[16 + PATH_MAX];

		escaped = shell_arg_escape(src, ops_shell_type(ops));
		if(escaped == NULL)
			return OPS_FAILED;

		snprintf(cmd, sizeof(cmd), "rm -rf %s", escaped);
		LOG_INFO_MSG("Running rm command: \"%s\"", cmd);
		OpsResult result = run_operation_command(ops, cmd, cancellable);

		free(escaped);
		return result;
#else
		if(is_dir(src))
		{
			char path[PATH_MAX + 1];
			int err;

			copy_str(path, sizeof(path), src);
			internal_to_system_slashes(path);

			wchar_t *utf16_path = utf8_to_utf16(path);

			/* SHFileOperationW requires pFrom to be double-nul terminated. */
			const size_t len = wcslen(utf16_path);
			wchar_t *new_utf16_path = reallocarray(utf16_path, len + 1U + 1U,
					sizeof(*utf16_path));
			if(new_utf16_path == NULL)
			{
				free(utf16_path);
				return OPS_FAILED;
			}

			utf16_path = new_utf16_path;
			utf16_path[len + 1U] = L'\0';

			SHFILEOPSTRUCTW fo = {
				.hwnd = NULL,
				.wFunc = FO_DELETE,
				.pFrom = utf16_path,
				.pTo = NULL,
				.fFlags = FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI,
			};
			err = SHFileOperationW(&fo);

			log_msg("Error: %d", err);
			free(utf16_path);

			return result_from_code(err);
		}
		else
		{
			wchar_t *const utf16_path = utf8_to_utf16(src);
			DWORD attributes = GetFileAttributesW(utf16_path);
			if(attributes & FILE_ATTRIBUTE_READONLY)
			{
				SetFileAttributesW(utf16_path, attributes & ~FILE_ATTRIBUTE_READONLY);
			}

			BOOL success = DeleteFileW(utf16_path);
			if(!success)
			{
				LOG_WERROR(GetLastError());
			}

			free(utf16_path);
			return result_from_code(!success);
		}
#endif
	}

	io_args_t args = {
		.arg1.path = src,
	};
	return exec_io_op(ops, &ior_rm, &args, cancellable);
}

/* OP_COPY operation handler.  Copies file/directory without overwriting
 * destination files (when it's supported by the system).  Returns status. */
static OpsResult
op_copy(ops_t *ops, void *data, const char src[], const char dst[])
{
	return op_cp(ops, data, src, dst, CA_FAIL);
}

/* OP_COPYF operation handler.  Copies file/directory overwriting destination
 * files.  Returns status. */
static OpsResult
op_copyf(ops_t *ops, void *data, const char src[], const char dst[])
{
	return op_cp(ops, data, src, dst, CA_OVERWRITE);
}

/* OP_COPYA operation handler.  Copies file appending rest of the source file to
 * the destination.  Returns status. */
static OpsResult
op_copya(ops_t *ops, void *data, const char src[], const char dst[])
{
	return op_cp(ops, data, src, dst, CA_APPEND);
}

/* Copies file/directory overwriting/appending destination files if requested.
 * Returns status. */
static OpsResult
op_cp(ops_t *ops, void *data, const char src[], const char dst[],
		ConflictAction conflict_action)
{
	if(conflict_action != CA_OVERWRITE || !ops_trash_on_overwrite(ops))
	{
		return cp_internal(ops, data, src, dst, conflict_action, NULL);
	}

	const int deep_copy = ((data_flags(data) & DF_DEEP_COPY) != 0);

	OpsResult result = OPS_FAILED;
	trashing_t trashing = { .ops = ops };
	if(ops_uses_syscalls(ops) ||
			trash_cmd_conflicts(&trashing, src, dst, deep_copy) == 0)
	{
		result = cp_internal(ops, data, src, dst, conflict_action, &trashing);
	}
	trashing_finish(&trashing);
	return result;
}

/* Implementation of op_cp().  Non-NULL trashing enables moving files that are
 * overwritten by system calls to trash.  Returns status. */
static OpsResult
cp_internal(ops_t *ops, void *data, const char src[], const char dst[],
		ConflictAction conflict_action, trashing_t *trashing)
{
	const int cancellable = ((data_flags(data) & DF_NO_CANCEL) == 0);
	const int deep_copy = ((data_flags(data) & DF_DEEP_COPY) != 0);
	const int fast_file_cloning = (ops == NULL)
	                             ? cfg.fast_file_cloning
	                             : ops->fast_file_cloning;
	const int data_sync = (ops == NULL ? cfg.data_sync : ops->data_sync);

	if(!ops_uses_syscalls(ops))
	{
#ifndef _WIN32
		char *escaped_src, *escaped_dst;
		char cmd[6 + PATH_MAX*2 + 1];

		escaped_src = shell_arg_escape(src, ops_shell_type(ops));
		escaped_dst = shell_arg_escape(dst, ops_shell_type(ops));
		if(escaped_src == NULL || escaped_dst == NULL)
		{
			free(escaped_dst);
			free(escaped_src);
			return OPS_FAILED;
		}

		snprintf(cmd, sizeof(cmd),
				"cp %s %s %s -R " PRESERVE_FLAGS " %s %s",
				(conflict_action == CA_FAIL) ? NO_CLOBBER : "",
				fast_file_cloning ? REFLINK_AUTO : "",
				deep_copy ? "-L" : "",
				escaped_src, escaped_dst);
		LOG_INFO_MSG("Running cp command: \"%s\"", cmd);
		OpsResult result = run_operation_command(ops, cmd, cancellable);

		free(escaped_dst);
		free(escaped_src);
		return result;
#else
		int ret;

		if(is_dir(src))
		{
			char *src_copy = strdup(src);
			internal_to_system_slashes(src_copy);

			char *dst_copy = strdup(dst);
			internal_to_system_slashes(dst_copy);

			char *escaped_src = shell_arg_escape(src_copy, ST_CMD);
			free(src_copy);

			char *escaped_dst = shell_arg_escape(dst_copy, ST_CMD);
			free(dst_copy);

			char cmd[6 + PATH_MAX*2 + 1];
			snprintf(cmd, sizeof(cmd), "xcopy %s %s ", escaped_src, escaped_dst);
			free(escaped_src);
			free(escaped_dst);

			if(!deep_copy && is_vista_and_above())
			{
				strcat(cmd, "/B ");
			}
			if(conflict_action != CA_FAIL)
			{
				strcat(cmd, "/Y ");
			}
			strcat(cmd, "/E /I /H /R > NUL");
			ret = os_system(cmd);
		}
		else
		{
			wchar_t *const utf16_src = utf8_to_utf16(src);
			wchar_t *const utf16_dst = utf8_to_utf16(dst);
			ret = (CopyFileW(utf16_src, utf16_dst, 0) == 0);
			free(utf16_dst);
			free(utf16_src);
		}

		return result_from_code(ret);
#endif
	}

	io_args_t args = {
		.arg1.src = src,
		.arg2.dst = dst,
		.arg3.crs = ca_to_crs(conflict_action),
		.arg4 = {
			.fast_file_cloning = fast_file_cloning,
			.data_sync = data_sync,
			.deep_copying = deep_copy,
		},
	};
	if(trashing != NULL)
	{
		args.overwrite.hook = &trash_hook;
		args.overwrite.arg = trashing;
	}
	return exec_io_op(ops, &ior_cp, &args, cancellable);
}

/* OP_MOVE operation handler.  Moves file/directory without overwriting
 * destination files (when it's supported by the system).  Returns status. */
static OpsResult
op_move(ops_t *ops, void *data, const char src[], const char dst[])
{
	return op_mv(ops, data, src, dst, CA_FAIL);
}

/* OP_MOVEF operation handler.  Moves file/directory overwriting destination
 * files.  Returns status. */
static OpsResult
op_movef(ops_t *ops, void *data, const char src[], const char dst[])
{
	return op_mv(ops, data, src, dst, CA_OVERWRITE);
}

/* OP_MOVEA operation handler.  Moves file appending rest of the source file to
 * the destination.  Returns status. */
static OpsResult
op_movea(ops_t *ops, void *data, const char src[], const char dst[])
{
	return op_mv(ops, data, src, dst, CA_APPEND);
}

/* Moves file/directory overwriting/appending destination files if requested.
 * Returns status. */
static OpsResult
op_mv(ops_t *ops, void *data, const char src[], const char dst[],
		ConflictAction conflict_action)
{
	if(conflict_action != CA_OVERWRITE || !ops_trash_on_overwrite(ops))
	{
		return mv_internal(ops, data, src, dst, conflict_action, NULL);
	}

	OpsResult result = OPS_FAILED;
	trashing_t trashing = { .ops = ops };
	if(ops_uses_syscalls(ops) ||
			trash_cmd_conflicts(&trashing, src, dst, /*deep=*/0) == 0)
	{
		result = mv_internal(ops, data, src, dst, conflict_action, &trashing);
	}
	trashing_finish(&trashing);
	return result;
}

/* Implementation of op_mv().  Non-NULL trashing enables moving files that are
 * overwritten by system calls to trash.  Returns status. */
static OpsResult
mv_internal(ops_t *ops, void *data, const char src[], const char dst[],
		ConflictAction conflict_action, trashing_t *trashing)
{
	const int cancellable = ((data_flags(data) & DF_NO_CANCEL) == 0);

	OpsResult result;

	if(!ops_uses_syscalls(ops))
	{
#ifndef _WIN32
		struct stat st;
		char *escaped_src, *escaped_dst;
		char cmd[6 + PATH_MAX*2 + 1];

		if(conflict_action == CA_FAIL && os_lstat(dst, &st) == 0 &&
				!is_case_change(src, dst))
		{
			return OPS_FAILED;
		}

		escaped_src = shell_arg_escape(src, ops_shell_type(ops));
		escaped_dst = shell_arg_escape(dst, ops_shell_type(ops));
		if(escaped_src == NULL || escaped_dst == NULL)
		{
			free(escaped_dst);
			free(escaped_src);
			return OPS_FAILED;
		}

		snprintf(cmd, sizeof(cmd), "mv %s %s %s",
				(conflict_action == CA_FAIL) ? NO_CLOBBER : "",
				escaped_src, escaped_dst);
		free(escaped_dst);
		free(escaped_src);

		LOG_INFO_MSG("Running mv command: \"%s\"", cmd);
		result = run_operation_command(ops, cmd, cancellable);
#else
		wchar_t *const utf16_src = utf8_to_utf16(src);
		wchar_t *const utf16_dst = utf8_to_utf16(dst);

		BOOL success = MoveFileW(utf16_src, utf16_dst);

		free(utf16_src);
		free(utf16_dst);

		if(!success && GetLastError() == 5)
		{
			const OpsResult r = op_cp(ops, data, src, dst, conflict_action);
			if(r != OPS_SUCCEEDED)
			{
				return r;
			}
			return op_removesl(ops, data, src, NULL);
		}
		result = result_from_code(!success);
#endif
	}
	else
	{
		io_args_t args = {
			.arg1.src = src,
			.arg2.dst = dst,
			.arg3.crs = ca_to_crs(conflict_action),
			.arg4 = {
				/* It's safe to always use fast file cloning on moving files. */
				.fast_file_cloning = 1,
				.data_sync = (ops == NULL ? cfg.data_sync : ops->data_sync),
			},
		};
		if(trashing != NULL)
		{
			args.overwrite.hook = &trash_hook;
			args.overwrite.arg = trashing;
		}

		result = exec_io_op(ops, &ior_mv, &args, cancellable);
	}

	/* Accounting for background jobs might take some kind of a queue of events
	 * to handle both internal updates and app.fsop Lua event. */
	if(result == OPS_SUCCEEDED && !ops_runs_in_bg(ops))
	{
		trash_file_moved(src, dst);
		bmarks_file_moved(src, dst);
	}

	return result;
}

/* Maps conflict action to conflict resolution strategy of i/o modules.  Returns
 * conflict resolution strategy type. */
static IoCrs
ca_to_crs(ConflictAction conflict_action)
{
	switch(conflict_action)
	{
		case CA_FAIL:      return IO_CRS_FAIL;
		case CA_OVERWRITE: return IO_CRS_REPLACE_FILES;
		case CA_APPEND:    return IO_CRS_APPEND_TO_FILES;
	}
	assert(0 && "Unhandled conflict action.");
	return IO_CRS_FAIL;
}

/* Moves to trash files that would be overwritten by copying or moving src to
 * dst using external commands.  Returns zero on success, otherwise non-zero is
 * returned. */
static int
trash_cmd_conflicts(trashing_t *trashing, const char src[], const char dst[],
		int deep)
{
#ifndef _WIN32
	/* cp and mv put source inside of destination if it's a directory. */
	if(is_dir(dst))
	{
		char *const target = join_paths(dst, get_last_path_component(src));
		const int error = trash_conflicts(trashing, src, target, deep);
		free(target);
		return error;
	}
#endif

	return trash_conflicts(trashing, src, dst, deep);
}

/* Moves to trash files at dst that would be overwritten by files from src,
 * descending into directories that would be merged.  Returns zero on success,
 * otherwise non-zero is returned. */
static int
trash_conflicts(trashing_t *trashing, const char src[], const char dst[],
		int deep)
{
	struct stat src_st, dst_st;
	if((deep ? os_stat : os_lstat)(src, &src_st) != 0 ||
			os_lstat(dst, &dst_st) != 0)
	{
		/* Nothing to overwrite. */
		return 0;
	}

	const int src_dir = S_ISDIR(src_st.st_mode);
	const int dst_dir = S_ISDIR(dst_st.st_mode);
	if(!src_dir && !dst_dir)
	{
		return trashing_add(trashing, dst);
	}
	if(!src_dir || !dst_dir)
	{
		/* Mismatch of file types results in an error, not in an overwrite. */
		return 0;
	}

	DIR *const dir = os_opendir(src);
	if(dir == NULL)
	{
		return 0;
	}

	int error = 0;
	struct dirent *d;
	while(error == 0 && (d = os_readdir(dir)) != NULL)
	{
		if(is_builtin_dir(d->d_name))
		{
			continue;
		}

		char *const src_path = join_paths(src, d->d_name);
		char *const dst_path = join_paths(dst, d->d_name);
		error = trash_conflicts(trashing, src_path, dst_path, deep);
		free(dst_path);
		free(src_path);
	}
	os_closedir(dir);

	return error;
}

/* Implementation of overwrite hook for I/O modules that moves files to trash.
 * Returns zero on success, otherwise non-zero is returned. */
static int
trash_hook(void *arg, const char path[],
		const io_cancellation_t *cancellation)
{
	trashing_t *const trashing = arg;

	/* The file is a leftover of a failed attempt to overwrite the original,
	 * which is already in trash. */
	if(is_in_string_array(trashing->paths.items, trashing->paths.nitems, path))
	{
		return 0;
	}

	char *const trashed = trash_nested(trashing->ops, path, cancellation);
	if(trashed == NULL)
	{
		return 1;
	}

	trashing_remember(trashing, path, trashed);
	return 0;
}

/* Moves file to trash before running an operation and remembers where it went.
 * Returns zero on success, otherwise non-zero is returned. */
static int
trashing_add(trashing_t *trashing, const char path[])
{
	char *const trashed = ops_trash_file(trashing->ops, path);
	if(trashed == NULL)
	{
		return 1;
	}

	trashing_remember(trashing, path, trashed);
	return 0;
}

/* Records that file at the path was moved to trash as trashed.  Takes ownership
 * of trashed.  Failing to remember the file isn't an error, it just won't be
 * restored if the operation fails. */
static void
trashing_remember(trashing_t *trashing, const char path[], char trashed[])
{
	const int n = trashing->paths.nitems;
	if(add_to_string_array(&trashing->paths.items, n, path) != n + 1)
	{
		free(trashed);
		return;
	}
	if(put_into_string_array(&trashing->trashed.items, n, trashed) != n + 1)
	{
		free(trashing->paths.items[n]);
		free(trashed);
		return;
	}

	trashing->paths.nitems = n + 1;
	trashing->trashed.nitems = n + 1;
}

/* Restores trashed files whose original location wasn't occupied (because the
 * operation has failed or was cancelled) and frees resources of the
 * trashing. */
static void
trashing_finish(trashing_t *trashing)
{
	int i;
	for(i = 0; i < trashing->paths.nitems; ++i)
	{
		ops_untrash_file(trashing->ops, trashing->paths.items[i],
				trashing->trashed.items[i]);
	}

	free_string_array(trashing->paths.items, trashing->paths.nitems);
	free_string_array(trashing->trashed.items, trashing->trashed.nitems);
}

int
ops_trash_on_overwrite(const ops_t *ops)
{
	return (ops != NULL && ops->trash_on_overwrite);
}

char *
ops_trash_file(ops_t *ops, const char path[])
{
	char *const trashed = gen_trash_path(path);
	if(trashed == NULL)
	{
		return NULL;
	}

	/* This goes through the regular move to respect 'syscalls', to be cancellable
	 * and to account for progress just like deletion to trash does. */
	void *flags = ops_flags(DF_NONE);
	const OpsResult result = perform_operation(OP_MOVE, ops, flags, path,
			trashed);

	/* Like with deletion, external command might report success on
	 * cancellation. */
	if(result != OPS_SUCCEEDED || path_exists(path, NODEREF))
	{
		free(trashed);
		return NULL;
	}
	return trashed;
}

void
ops_untrash_file(ops_t *ops, const char path[], const char trashed[])
{
	if(!path_exists(path, NODEREF))
	{
		/* Not cancellable, because this is often done right after an operation got
		 * cancelled and cancellation request is still active at this point. */
		void *flags = ops_flags(DF_NO_CANCEL);
		(void)perform_operation(OP_MOVE, ops, flags, trashed, path);
	}
}

/* Generates path inside trash for a file at the path.  Returns newly allocated
 * string or NULL if the file can't be trashed. */
static char *
gen_trash_path(const char path[])
{
	if(trash_is_at_path(path) || trash_has_path(path))
	{
		return NULL;
	}

	char dir[strlen(path) + 1];
	copy_str(dir, sizeof(dir), path);
	remove_last_path_component(dir);

	return trash_gen_path(dir, get_last_path_component(path));
}

/* Moves file to trash while an I/O operation of the ops is in progress (from
 * its overwrite hook).  perform_operation() can't be used here as it isn't
 * reentrant: it resets state of the outer operation (current ops and UI
 * cancellation) and would mess up its progress estimates.  Cancellation of the
 * outer operation is respected.  Returns newly allocated path of the file
 * inside trash or NULL on error. */
static char *
trash_nested(ops_t *ops, const char path[],
		const io_cancellation_t *cancellation)
{
	char *const trashed = gen_trash_path(path);
	if(trashed == NULL)
	{
		return NULL;
	}

	io_args_t args = {
		.arg1.src = path,
		.arg2.dst = trashed,
		.arg3.crs = IO_CRS_FAIL,
		.arg4 = {
			.fast_file_cloning = 1,
			.data_sync = (ops == NULL ? cfg.data_sync : ops->data_sync),
		},

		.cancellation = *cancellation,
	};
	ioe_errlst_init(&args.result.errors);
	const IoRes result = ior_mv(&args);
	ioe_errlst_free(&args.result.errors);

	if(result != IO_RES_SUCCEEDED || path_exists(path, NODEREF))
	{
		free(trashed);
		return NULL;
	}

	/* Trash and bookmarks aren't safe to update from background threads. */
	if(!ops_runs_in_bg(ops))
	{
		trash_file_moved(path, trashed);
		bmarks_file_moved(path, trashed);
	}
	return trashed;
}

static OpsResult
op_chown(ops_t *ops, void *data, const char src[], const char dst[])
{
#ifndef _WIN32
	char cmd[10 + 32 + PATH_MAX];
	char *escaped;
	uid_t uid = (uid_t)(long)data;

	escaped = shell_arg_escape(src, ops_shell_type(ops));
	snprintf(cmd, sizeof(cmd), "chown -fR %u %s", uid, escaped);
	free(escaped);

	LOG_INFO_MSG("Running chown command: \"%s\"", cmd);
	return run_operation_command(ops, cmd, 1);
#else
	return OPS_FAILED;
#endif
}

static OpsResult
op_chgrp(ops_t *ops, void *data, const char src[], const char dst[])
{
#ifndef _WIN32
	char cmd[10 + 32 + PATH_MAX];
	char *escaped;
	gid_t gid = (gid_t)(long)data;

	escaped = shell_arg_escape(src, ops_shell_type(ops));
	snprintf(cmd, sizeof(cmd), "chown -fR :%u %s", gid, escaped);
	free(escaped);

	LOG_INFO_MSG("Running chgrp command: \"%s\"", cmd);
	return run_operation_command(ops, cmd, 1);
#else
	return OPS_FAILED;
#endif
}

#ifndef _WIN32
static OpsResult
op_chmod(ops_t *ops, void *data, const char src[], const char dst[])
{
	char cmd[128 + PATH_MAX];
	char *escaped;

	escaped = shell_arg_escape(src, ops_shell_type(ops));
	snprintf(cmd, sizeof(cmd), "chmod %s %s", (char *)data, escaped);
	free(escaped);

	LOG_INFO_MSG("Running chmod command: \"%s\"", cmd);
	return run_operation_command(ops, cmd, 1);
}

static OpsResult
op_chmodr(ops_t *ops, void *data, const char src[], const char dst[])
{
	char cmd[128 + PATH_MAX];
	char *escaped;

	escaped = shell_arg_escape(src, ops_shell_type(ops));
	snprintf(cmd, sizeof(cmd), "chmod -R %s %s", (char *)data, escaped);
	free(escaped);

	LOG_INFO_MSG("Running chmodr command: \"%s\"", cmd);
	return run_operation_command(ops, cmd, 1);
}
#else
static OpsResult
op_addattr(ops_t *ops, void *data, const char src[], const char dst[])
{
	const DWORD add_mask = (size_t)data;
	wchar_t *const utf16_path = utf8_to_utf16(src);
	const DWORD attrs = GetFileAttributesW(utf16_path);
	if(attrs == INVALID_FILE_ATTRIBUTES)
	{
		free(utf16_path);
		LOG_WERROR(GetLastError());
		return OPS_FAILED;
	}
	if(!SetFileAttributesW(utf16_path, attrs | add_mask))
	{
		free(utf16_path);
		LOG_WERROR(GetLastError());
		return OPS_FAILED;
	}
	free(utf16_path);
	return OPS_SUCCEEDED;
}

static OpsResult
op_subattr(ops_t *ops, void *data, const char src[], const char dst[])
{
	const DWORD sub_mask = (size_t)data;
	wchar_t *const utf16_path = utf8_to_utf16(src);
	const DWORD attrs = GetFileAttributesW(utf16_path);
	if(attrs == INVALID_FILE_ATTRIBUTES)
	{
		free(utf16_path);
		LOG_WERROR(GetLastError());
		return OPS_FAILED;
	}
	if(!SetFileAttributesW(utf16_path, attrs & ~sub_mask))
	{
		free(utf16_path);
		LOG_WERROR(GetLastError());
		return OPS_FAILED;
	}
	free(utf16_path);
	return OPS_SUCCEEDED;
}
#endif

static OpsResult
op_symlink(ops_t *ops, void *data, const char src[], const char dst[])
{
	const int cancellable = ((data_flags(data) & DF_NO_CANCEL) == 0);

	if(!ops_uses_syscalls(ops))
	{
		char cmd[6 + PATH_MAX*2 + 1];
		OpsResult result;

		char *src_copy = strdup(src);
		char *dst_copy = strdup(dst);
		if(src_copy == NULL || dst_copy == NULL)
		{
			free(src_copy);
			free(dst_copy);
			return OPS_FAILED;
		}

		internal_to_system_slashes(src_copy);
		internal_to_system_slashes(dst_copy);

		ShellType shell_type = (get_env_type() == ET_UNIX) ? ops_shell_type(ops)
		                                                   : ST_CMD;

		char *escaped_src = shell_arg_escape(src_copy, shell_type);
		free(src_copy);

		char *escaped_dst = shell_arg_escape(dst_copy, shell_type);
		free(dst_copy);

		if(escaped_src == NULL || escaped_dst == NULL)
		{
			free(escaped_dst);
			free(escaped_src);
			return OPS_FAILED;
		}

#ifndef _WIN32
		snprintf(cmd, sizeof(cmd), "ln -s %s %s", escaped_src, escaped_dst);
		LOG_INFO_MSG("Running ln command: \"%s\"", cmd);
		result = run_operation_command(ops, cmd, cancellable);
#else
		char exe_dir[PATH_MAX + 2];
		if(get_exe_dir(exe_dir, ARRAY_LEN(exe_dir)) != 0)
		{
			free(escaped_dst);
			free(escaped_src);
			return OPS_FAILED;
		}

		internal_to_system_slashes(exe_dir);

		char helper[PATH_MAX + 16];
		snprintf(helper, sizeof(helper), "%s\\win_helper", exe_dir);

		char *escaped_helper = shell_arg_escape(helper, shell_type);

		snprintf(cmd, sizeof(cmd), "%s -s %s %s", escaped_helper, escaped_src,
				escaped_dst);
		free(escaped_helper);

		result = result_from_code(os_system(cmd));
#endif

		free(escaped_dst);
		free(escaped_src);
		return result;
	}

	io_args_t args = {
		.arg1.path = src,
		.arg2.target = dst,
		.arg3.crs = IO_CRS_REPLACE_FILES,
	};
	return exec_io_op(ops, &iop_ln, &args, cancellable);
}

static OpsResult
op_mkdir(ops_t *ops, void *data, const char src[], const char dst[])
{
	const int make_parents = ((data_flags(data) & DF_MAKE_PARENTS) != 0);

	if(!ops_uses_syscalls(ops))
	{
#ifndef _WIN32
		char cmd[128 + PATH_MAX];
		char *escaped;

		escaped = shell_arg_escape(src, ops_shell_type(ops));
		snprintf(cmd, sizeof(cmd), "mkdir %s %s", make_parents ? "-p" : "",
				escaped);
		free(escaped);
		LOG_INFO_MSG("Running mkdir command: \"%s\"", cmd);
		return run_operation_command(ops, cmd, 1);
#else
		if(!make_parents)
		{
			wchar_t *const utf16_path = utf8_to_utf16(src);
			BOOL success = CreateDirectoryW(utf16_path, NULL);
			free(utf16_path);
			return result_from_code(!success);
		}
		else
		{
			char *const partial_path = strdup(src);
			char *part = partial_path + (is_path_absolute(src) ? 2 : 0);
			char *state = NULL;

			while((part = split_and_get(part, '/', &state)) != NULL)
			{
				if(!is_dir(partial_path))
				{
					wchar_t *const utf16_path = utf8_to_utf16(partial_path);
					if(!CreateDirectoryW(utf16_path, NULL))
					{
						free(utf16_path);
						free(partial_path);
						return OPS_FAILED;
					}
					free(utf16_path);
				}
			}
			free(partial_path);
			return OPS_SUCCEEDED;
		}
#endif
	}

	io_args_t args = {
		.arg1.path = src,
		.arg2.process_parents = make_parents,
		.arg3.mode = 0755,
	};
	return exec_io_op(ops, &iop_mkdir, &args, 0);
}

/* Turns a pointer-to-void into data flags or asserts.  Returns the flags. */
static DataFlags
data_flags(void *data)
{
	assert((uintptr_t)data < DF_LIMIT_VALUE && "Got pointer instead of flags.");
	return (DataFlags)(uintptr_t)data;
}

static OpsResult
op_rmdir(ops_t *ops, void *data, const char src[], const char dst[])
{
	if(!ops_uses_syscalls(ops))
	{
#ifndef _WIN32
		char cmd[128 + PATH_MAX];
		char *escaped;

		escaped = shell_arg_escape(src, ops_shell_type(ops));
		snprintf(cmd, sizeof(cmd), "rmdir %s", escaped);
		free(escaped);
		LOG_INFO_MSG("Running rmdir command: \"%s\"", cmd);
		return run_operation_command(ops, cmd, 1);
#else
		wchar_t *const utf16_path = utf8_to_utf16(src);
		const BOOL success = RemoveDirectoryW(utf16_path);
		free(utf16_path);
		return result_from_code(!success);
#endif
	}

	io_args_t args = {
		.arg1.path = src,
	};
	return exec_io_op(ops, &iop_rmdir, &args, 0);
}

static OpsResult
op_mkfile(ops_t *ops, void *data, const char src[], const char dst[])
{
	if(!ops_uses_syscalls(ops))
	{
#ifndef _WIN32
		char cmd[128 + PATH_MAX];
		char *escaped;

		escaped = shell_arg_escape(src, ops_shell_type(ops));
		snprintf(cmd, sizeof(cmd), "touch %s", escaped);
		free(escaped);
		LOG_INFO_MSG("Running touch command: \"%s\"", cmd);
		return run_operation_command(ops, cmd, 1);
#else
		HANDLE hfile;

		wchar_t *const utf16_path = utf8_to_utf16(src);
		hfile = CreateFileW(utf16_path, 0, 0, NULL, CREATE_NEW,
				FILE_ATTRIBUTE_NORMAL, NULL);
		free(utf16_path);
		if(hfile == INVALID_HANDLE_VALUE)
		{
			return OPS_FAILED;
		}

		CloseHandle(hfile);
		return OPS_SUCCEEDED;
#endif
	}

	io_args_t args = {
		.arg1.path = src,
	};
	return exec_io_op(ops, &iop_mkfile, &args, 0);
}

/* Checks whether specific operation should use system calls.  Returns non-zero
 * if so, otherwise zero is returned. */
static int
ops_uses_syscalls(const ops_t *ops)
{
	return ops == NULL ? cfg.use_system_calls : ops->use_system_calls;
}

/* Retrieves shell type for the operation.  Returns the type. */
static ShellType
ops_shell_type(const ops_t *ops)
{
	return (ops == NULL ? curr_stats.shell_type : (ShellType)ops->shell_type);
}

/* Executes i/o operation with some predefined pre/post actions.  Returns
 * status. */
static OpsResult
exec_io_op(ops_t *ops, IoRes (*func)(io_args_t *), io_args_t *args,
		int cancellable)
{
	args->estim = (ops == NULL) ? NULL : ops->estim;

	if(ops != NULL)
	{
		if(!ops->bg)
		{
			args->confirm = &confirm_overwrite;
			args->result.errors_cb = &dispatch_error;
		}

		ioe_errlst_init(&args->result.errors);
	}

	if(cancellable)
	{
		if(ops_runs_in_bg(ops))
		{
			args->cancellation.arg = ops->bg_op;
			args->cancellation.hook = &bg_cancellation_hook;
		}
		else
		{
			/* ui_cancellation_push_off() should be called outside of this unit to
			 * allow bulking several operations together. */
			ui_cancellation_enable();
			args->cancellation.hook = &ui_cancellation_hook;
		}
	}

	curr_ops = ops;
	OpsResult result = OPS_FAILED;
	IoRes io_res = func(args);
	switch(io_res)
	{
		case IO_RES_SUCCEEDED: result = OPS_SUCCEEDED; break;
		case IO_RES_SKIPPED:   result = OPS_SKIPPED; break;
		case IO_RES_FAILED:    result = OPS_FAILED; break;
		case IO_RES_ABORTED:   result = OPS_FAILED; break;
	}
	curr_ops = NULL;

	if(cancellable && (ops == NULL || !ops->bg))
	{
		ui_cancellation_disable();
	}

	if(ops != NULL)
	{
		if(io_res == IO_RES_ABORTED)
		{
			ops->aborted = 1;
		}

		size_t len = (ops->errors == NULL) ? 0U : strlen(ops->errors);
		char *const suffix = ioe_errlst_to_str(&args->result.errors);

		if(len != 0U)
		{
			(void)strappend(&ops->errors, &len, "\n");
		}
		(void)strappend(&ops->errors, &len, suffix);

		free(suffix);
		ioe_errlst_free(&args->result.errors);
	}

	return result;
}

/* Asks user to confirm file overwrite.  Returns non-zero on positive user
 * answer, otherwise zero is returned. */
static int
confirm_overwrite(io_args_t *args, const char src[], const char dst[])
{
	/* TODO: think about adding "append" and "rename" options here. */
	static const response_variant responses[] = {
		{ .key = 'y', .descr = "[y]es/", },
		{ .key = 'Y', .descr = "[Y]es for all/", },
		{ .key = 'n', .descr = "[n]o/", },
		{ .key = 'N', .descr = "[N]o for all", },
		{ },
	};

	char *title;
	char *msg;
	char response;
	char *src_dir, *dst_dir;
	const char *fname = get_last_path_component(dst);

	if(curr_ops->crp != CRP_ASK)
	{
		return (curr_ops->crp == CRP_OVERWRITE_ALL) ? 1 : 0;
	}

	src_dir = pretty_dir_path(src);
	dst_dir = pretty_dir_path(dst);

	title = format_str("File overwrite while %s", curr_ops->descr);
	msg = format_str("Overwrite \"%s\" in\n%s\nwith \"%s\" from\n%s\n?", fname,
			dst_dir, fname, src_dir);

	free(dst_dir);
	free(src_dir);

	response = prompt_user(args, title, msg, responses);

	free(msg);
	free(title);

	switch(response)
	{
		case 'Y': curr_ops->crp = CRP_OVERWRITE_ALL; /* Fall through. */
		case 'y': return 1;

		case 'N': curr_ops->crp = CRP_SKIP_ALL; /* Fall through. */
		case 'n': return 0;

		default:
			assert(0 && "Unexpected response.");
			return 0;
	}
}

/* Prepares path to presenting to the user.  Returns newly allocated string,
 * which should be freed by the caller, or NULL if there is not enough
 * memory. */
static char *
pretty_dir_path(const char path[])
{
	char dir_only[strlen(path) + 1];
	char canonic[PATH_MAX + 1];

	copy_str(dir_only, sizeof(dir_only), path);
	remove_last_path_component(dir_only);
	canonicalize_path(dir_only, canonic, sizeof(canonic));

	return strdup(canonic);
}

/* Asks user what to do with encountered error.  Returns the response. */
static IoErrCbResult
dispatch_error(io_args_t *args, const ioe_err_t *err)
{
	static const response_variant responses[] = {
		{ .key = 'r', .descr = "[r]etry/", },
		{ .key = 'i', .descr = "[i]gnore/", },
		{ .key = 'I', .descr = "[I]gnore for all/", },
		{ .key = 'a', .descr = "[a]bort", },
		{ },
	};

	char *title;
	char *msg;
	char response;

	if(curr_ops->choose == NULL)
	{
		return IO_ECR_BREAK;
	}

	if(curr_ops->erp == ERP_IGNORE_ALL)
	{
		return IO_ECR_IGNORE;
	}

	title = format_str("Error while %s", curr_ops->descr);
	msg = ioe_err_to_str(err);

	response = prompt_user(args, title, msg, responses);

	free(msg);
	free(title);

	switch(response)
	{
		case 'r': return IO_ECR_RETRY;

		case 'I': curr_ops->erp = ERP_IGNORE_ALL; /* Fall through. */
		case 'i': return IO_ECR_IGNORE;

		case 'a': return IO_ECR_BREAK;

		default:
			assert(0 && "Unexpected response.");
			return 0;
	}
}

/* prompt_msg_custom() wrapper that takes care of interaction if cancellation is
 * active. */
static char
prompt_user(const io_args_t *args, const char title[], const char msg[],
		const response_variant variants[])
{
	/* Active cancellation conflicts with input processing by putting terminal in
	 * a cooked mode. */
	ui_cancellation_push_off();

	const custom_prompt_t prompt = {
		.title = title,
		.message = msg,
		.variants = variants,
	};
	char response = curr_ops->choose(&prompt);

	ui_cancellation_pop();

	return response;
}

/* Implementation of cancellation hook for I/O unit. */
static int
ui_cancellation_hook(void *arg)
{
	return ui_cancellation_requested();
}

#ifndef _WIN32

/* Runs command in background and displays its errors to a user.  To determine
 * an error uses both stderr stream and exit status.  Returns status. */
static OpsResult
run_operation_command(ops_t *ops, char cmd[], int cancellable)
{
	if(!cancellable)
	{
		return result_from_code(bg_and_wait_for_errors(cmd, &no_cancellation));
	}

	if(ops_runs_in_bg(ops))
	{
		const cancellation_t bg_cancellation_info = {
			.arg = ops->bg_op,
			.hook = &bg_cancellation_hook,
		};
		return result_from_code(bg_and_wait_for_errors(cmd, &bg_cancellation_info));
	}
	else
	{
		/* ui_cancellation_push_off() should be called outside this unit to allow
		 * bulking several operations together. */
		ui_cancellation_enable();
		OpsResult result =
			result_from_code(bg_and_wait_for_errors(cmd, &ui_cancellation_info));
		ui_cancellation_disable();
		return result;
	}
}

#endif

/* Checks whether operation is a background one.  The parameter can be NULL.
 * Returns non-zero for background operations. */
static int
ops_runs_in_bg(const ops_t *ops)
{
	return (ops != NULL && ops->bg);
}

/* Implementation of cancellation hook for background tasks. */
static int
bg_cancellation_hook(void *arg)
{
	return bg_op_cancelled(arg);
}

/* Turns exit code into OpsResult.  Returns OpsResult. */
static OpsResult
result_from_code(int exit_code)
{
	return (exit_code == 0 ? OPS_SUCCEEDED : OPS_FAILED);
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 filetype=c : */
