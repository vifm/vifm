/* vifm
 * Copyright (C) 2001 Ken Steen.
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

#include "fops_rename.h"

#include <assert.h> /* assert() */
#include <ctype.h> /* isdigit() */
#include <stdlib.h> /* free() malloc() */
#include <string.h> /* memset() strcmp() strdup() strlen() */

#include "cfg/config.h"
#include "compat/os.h"
#include "modes/dialogs/msg_dialog.h"
#include "modes/wk.h"
#include "ui/fileview.h"
#include "ui/statusbar.h"
#include "utils/fs.h"
#include "utils/path.h"
#include "utils/regexp.h"
#include "utils/str.h"
#include "utils/string_array.h"
#include "utils/utils.h"
#include "cmd_completion.h"
#include "filelist.h"
#include "flist_sel.h"
#include "fops_common.h"
#include "ops.h"
#include "undo.h"

/* Marks computed by verify_list() for files being renamed. */
typedef struct
{
	char *is_dup;      /* Target name is a name of another renamed file. */
	char *is_conflict; /* Target name is a name of an existing file. */
}
rename_marks_t;

/* Files that were moved out of the way of renames. */
typedef struct
{
	strlist_t paths;   /* Original paths of trashed files. */
	strlist_t trashed; /* Paths of trashed files inside trash. */
}
removed_targets_t;

static void rename_file_cb(const char new_name[], void *arg);
static int is_overwritable(const char path[], const char dir[]);
static int prompt_overwrite(char *paths[], int npaths);
static int remove_target(const char path[], char **trashed);
static int remove_targets(const char dir[], char *dst[], const char is_conflict[],
		int len, removed_targets_t *removed);
static void restore_targets(removed_targets_t *removed);
static int complete_filename_only(const char str[], void *arg);
static char ** list_files_to_rename(view_t *view, int recursive, int *len);
static int verify_list(char *files[], int nfiles, char *names[], int nnames,
		char **error, void *data);
static char ** add_files_to_list(const char base[], const char path[],
		char *files[], int *len);
static int check_conflicts(char *files[], char *names[], int len,
		const char is_conflict[], char **error);
static int perform_renaming(view_t *view, char *files[], char is_dup[],
		const char is_conflict[], int len, char *dst[]);
TSTATIC const char * incdec_name(const char fname[], int k);
static int count_digits(int number);
static const char * substitute_tr(const char name[], const char pattern[],
		const char sub[]);
static int schedule_a_rename(dir_entry_t *entry, const char new_fname[],
		int case_change, strlist_t *new_paths);
static int rename_marked(view_t *view, const char desc[], const char lhs[],
		const char rhs[], char **new_paths);

void
fops_rename_current(view_t *view, int name_only)
{
	/* Temporary storage for extension of file being renamed in name-only mode.
	 * There is no nesting of renames, so single static buffer is enough. */
	static char rename_file_ext[NAME_MAX + 1];

	const dir_entry_t *const curr = get_current_entry(view);
	char filename[strlen(curr->name) + 1];

	if(!fops_view_can_be_changed(view))
	{
		return;
	}
	if(fentry_is_fake(curr))
	{
		return;
	}
	if(is_parent_dir(curr->name))
	{
		show_error_msg("Rename error",
				"You can't rename parent directory this way");
		return;
	}

	copy_str(filename, sizeof(filename), curr->name);
	if(name_only)
	{
		copy_str(rename_file_ext, sizeof(rename_file_ext), cut_extension(filename));
	}
	else
	{
		rename_file_ext[0] = '\0';
	}

	flist_sel_stash(view);
	fops_prompt_path(name_only ? "New name root: " : "New full name: ", filename,
		  &rename_file_cb, rename_file_ext, &complete_filename_only);
}

/* Callback for processing file rename query. */
static void
rename_file_cb(const char new_name[], void *arg)
{
	if(is_null_or_empty(new_name))
	{
		return;
	}

	const char *rename_file_ext = arg;

	char buf[MAX(COMMAND_GROUP_INFO_LEN, 10 + NAME_MAX + 1)];
	char new[strlen(new_name) + 1 + strlen(rename_file_ext) + 1 + 1];
	int mv_res;
	const dir_entry_t *const curr = get_current_entry(curr_view);

	/* Making copies as the list can be reloaded while a dialog is shown. */
	char fname[strlen(curr->name) + 1];
	char forigin[strlen(curr->origin) + 1];
	copy_str(fname, sizeof(fname), curr->name);
	copy_str(forigin, sizeof(forigin), curr->origin);

	if(contains_slash(new_name))
	{
		ui_sb_err("Name can not contain slash");
		curr_stats.save_msg = 1;
		return;
	}

	snprintf(new, sizeof(new), "%s%s%s", new_name,
			(rename_file_ext[0] == '\0') ? "" : ".", rename_file_ext);

	char new_path[PATH_MAX + 1];
	build_path(new_path, sizeof(new_path), forigin, new);

	char *error = NULL;
	const int check = fops_check_file_rename(forigin, fname, new, &error);
	free(error);
	if(check < 0)
	{
		return;
	}
	/* Zero means that target file already exists. */
	if(check == 0)
	{
		if(!is_overwritable(new_path, forigin))
		{
			show_error_msgf("Rename Error", "Can't overwrite \"%s\"", new);
			return;
		}

		char *paths[] = { new_path };
		if(!prompt_overwrite(paths, 1))
		{
			return;
		}
	}

	char *trashed = NULL;
	if(check == 0 && remove_target(new_path, &trashed) != 0)
	{
		show_error_msgf("Rename Error", "Failed to %s existing file:\n%s",
				cfg.use_trash ? "trash" : "remove", replace_home_part(new_path));
		return;
	}

	snprintf(buf, sizeof(buf), "rename in %s: %s to %s",
			replace_home_part(forigin), fname, new);
	un_group_open(buf);
	mv_res = fops_mv_file(fname, forigin, new, forigin, OP_MOVE, 1, NULL);
	un_group_close();

	if(trashed != NULL)
	{
		/* Bring replaced file back if nothing has taken its place. */
		ops_untrash_file(NULL, new_path, trashed);
		free(trashed);
	}

	if(mv_res != 0)
	{
		show_error_msg("Rename Error", "Rename operation failed");
		return;
	}

	/* Rename file in internal structures for correct positioning of cursor after
	 * reloading, as cursor will be positioned on the file with the same name. */
	char old_path[PATH_MAX + 1];
	build_path(old_path, sizeof(old_path), forigin, fname);
	dir_entry_t *const entry = entry_from_path(curr_view, curr_view->dir_entry,
			curr_view->list_rows, old_path);
	if(entry != NULL)
	{
		fentry_rename(curr_view, entry, new);
	}

	ui_view_schedule_reload(curr_view);
}

/* Checks whether existing file at the path can be replaced by a rename of a
 * file in the dir.  Removing it must not affect the dir (e.g., path is "." or
 * "..").  Returns non-zero if so, otherwise zero is returned. */
static int
is_overwritable(const char path[], const char dir[])
{
	return !is_in_subtree(dir, path, /*include_root=*/1);
}

/* Asks user whether existing files should be overwritten by the rename.
 * Returns non-zero if so, otherwise zero is returned. */
static int
prompt_overwrite(char *paths[], int npaths)
{
	enum { MAX_LISTED = 5 };

	static const response_variant responses[] = {
		{ .key = 'o', .descr = "[o]verwrite\n" },
		{ .key = NC_C_c, .descr = "\nEsc or Ctrl-C to abort" },
		{ },
	};

	char *list = NULL;
	size_t list_len = 0U;
	int i;
	for(i = 0; i < npaths && i < MAX_LISTED; ++i)
	{
		char *pretty = escape_unreadable(replace_home_part(paths[i]));
		(void)strappend(&list, &list_len, (i == 0 ? "" : "\n"));
		(void)strappend(&list, &list_len, pretty);
		free(pretty);
	}
	if(npaths > MAX_LISTED)
	{
		char *more = format_str("\n...and %d more", npaths - MAX_LISTED);
		(void)strappend(&list, &list_len, more);
		free(more);
	}

	const int single = (npaths == 1);
	char *msg = format_str("%s already exist%s:\n%s\n \n%s",
			single ? "Target file" : "Target files", single ? "s" : "",
			(list == NULL ? "" : list),
			cfg.use_trash ? (single ? "Overwriting moves it to trash."
			                        : "Overwriting moves them to trash.")
			              : (single ? "Overwriting removes it permanently."
			                        : "Overwriting removes them permanently."));
	free(list);

	const custom_prompt_t prompt = {
		.title = "File Conflict on Renaming",
		.message = msg,
		.variants = responses,
	};
	const char response = fops_options_prompt(&prompt);

	free(msg);
	return (response == 'o');
}

/* Removes file that is about to be overwritten by a rename or moves it to trash
 * if that's enabled.  Sets *trashed to path inside trash or to NULL.  Returns
 * zero on success, otherwise non-zero is returned. */
static int
remove_target(const char path[], char **trashed)
{
	*trashed = NULL;

	if(cfg.use_trash)
	{
		*trashed = ops_trash_file(NULL, path);
		return (*trashed == NULL);
	}

	return perform_operation(OP_REMOVESL, NULL, ops_flags(DF_NONE), path,
			NULL) != OPS_SUCCEEDED;
}

/* Removes (or trashes) existing files that are about to be overwritten by
 * renames to dst marked in is_conflict.  Paths in dst are relative to dir.
 * Records trashed files in *removed.  Returns zero on success, otherwise
 * non-zero is returned and nothing is left removed if possible. */
static int
remove_targets(const char dir[], char *dst[], const char is_conflict[],
		int len, removed_targets_t *removed)
{
	int i;
	for(i = 0; i < len; ++i)
	{
		if(!is_conflict[i])
		{
			continue;
		}

		char path[PATH_MAX + 1];
		to_canonic_path(dst[i], dir, path, sizeof(path));

		char *trashed;
		if(remove_target(path, &trashed) != 0)
		{
			show_error_msgf("Rename Error", "Failed to %s existing file:\n%s",
					cfg.use_trash ? "trash" : "remove", replace_home_part(path));
			restore_targets(removed);
			return 1;
		}

		if(trashed == NULL)
		{
			continue;
		}

		/* Failing to remember the file isn't an error, it just won't be restored
		 * if the rename fails. */
		const int n = removed->paths.nitems;
		if(add_to_string_array(&removed->paths.items, n, path) != n + 1)
		{
			free(trashed);
			continue;
		}
		if(put_into_string_array(&removed->trashed.items, n, trashed) != n + 1)
		{
			free(removed->paths.items[n]);
			free(trashed);
			continue;
		}
		removed->paths.nitems = n + 1;
		removed->trashed.nitems = n + 1;
	}
	return 0;
}

/* Brings back files removed by remove_targets() if nothing has taken their
 * place and frees resources of the structure. */
static void
restore_targets(removed_targets_t *removed)
{
	int i;
	for(i = 0; i < removed->paths.nitems; ++i)
	{
		ops_untrash_file(NULL, removed->paths.items[i],
				removed->trashed.items[i]);
	}

	free_string_array(removed->paths.items, removed->paths.nitems);
	free_string_array(removed->trashed.items, removed->trashed.nitems);
	removed->paths = (strlist_t){};
	removed->trashed = (strlist_t){};
}

/* Command-line file name completion callback.  Returns completion start
 * offset. */
static int
complete_filename_only(const char str[], void *arg)
{
	return filename_completion(str, CT_FILE_WOE, 0);
}

int
fops_rename(view_t *view, char *list[], int nlines, int recursive)
{
	/* Allow list of names in tests. */
	if(curr_stats.load_stage != 0 && recursive && nlines != 0)
	{
		ui_sb_err("Recursive rename doesn't accept list of new names");
		return 1;
	}
	if(!fops_view_can_be_changed(view))
	{
		return 0;
	}

	int nfiles;
	char **files = list_files_to_rename(view, recursive, &nfiles);
	/* No files to process. */
	if(nfiles == 0)
	{
		ui_sb_msg("0 files renamed");
		return 1;
	}

	char *is_dup = malloc(nfiles);
	char *is_conflict = malloc(nfiles);
	rename_marks_t marks = { .is_dup = is_dup, .is_conflict = is_conflict };
	if(is_dup == NULL || is_conflict == NULL)
	{
		free(is_dup);
		free(is_conflict);
		free_string_array(files, nfiles);
		show_error_msg("Memory Error", "Unable to allocate enough memory");
		return 0;
	}

	/* If we weren't given list of new file names, try to obtain it from the
	 * user. */
	const int from_file = (nlines == 0);
	if(from_file)
	{
		list = fops_query_list(nfiles, files, &nlines, 0, &verify_list, &marks);
	}

	if(nlines == 0)
	{
		ui_sb_msg("0 files renamed");
	}
	else
	{
		char *error_str = NULL;
		/* If external editing was involved, verify_list() was run above. */
		if(from_file ||
				verify_list(files, nfiles, list, nlines, &error_str, &marks))
		{
			const int renamed = perform_renaming(view, files, is_dup, is_conflict,
					nfiles, list);
			if(renamed >= 0)
			{
				ui_sb_msgf("%d item%s renamed", renamed, psuffix(renamed));
			}

			flist_sel_stash(view);
			redraw_view(view);
		}
		else if(error_str != NULL)
		{
			ui_sb_err(error_str);
		}
		free(error_str);
	}

	if(from_file)
	{
		free_string_array(list, nlines);
	}
	free_string_array(files, nfiles);
	free(is_dup);
	free(is_conflict);

	return 1;
}

/* Makes list of files to be renamed.  Always sets *len.  Returns list of files,
 * which might be empty (NULL). */
static char **
list_files_to_rename(view_t *view, int recursive, int *len)
{
	*len = 0;

	char **files = NULL;
	dir_entry_t *entry = NULL;
	while(iter_marked_entries(view, &entry))
	{
		char path[PATH_MAX + 1];
		get_short_path_of(view, entry, NF_NONE, 0, sizeof(path), path);

		if(recursive)
		{
			files = add_files_to_list(flist_get_dir(view), path, files, len);
		}
		else
		{
			*len = add_to_string_array(&files, *len, path);
		}
	}

	return files;
}

/* Checks that renaming can be performed.  Returns non-zero if so, otherwise
 * zero is returned along with setting *error. */
static int
verify_list(char *files[], int nfiles, char *names[], int nnames, char **error,
		void *data)
{
	rename_marks_t *const marks = data;
	memset(marks->is_dup, 0, nfiles);
	memset(marks->is_conflict, 0, nfiles);

	int ok = fops_is_name_list_ok(nfiles, nnames, names, error)
	      && fops_is_rename_list_ok(files, marks->is_dup, marks->is_conflict,
	                                nfiles, names, error)
	      && check_conflicts(files, names, nfiles, marks->is_conflict, error);

	if(ok)
	{
		int moves = fops_check_moves_on_rename(nfiles, names, files, error);
		if(moves < 0)
		{
			ok = 0;
		}
		else if(moves > 0)
		{
			const char *suffix = psuffix(moves);
			/* Stray space prevents removal of the line. */
			if(!prompt_msgf("Rename",
						"It appears that the rename list has %d move%s, which could have "
						"happened by mistake."
						"\n \n"
						"Perform the move%s?",
						moves, suffix, suffix))
			{
				put_string(error, format_str("%d unintended move%s", moves, suffix));
				ok = 0;
			}
		}
	}

	if(ok)
	{
		strlist_t conflicts = {};
		int i;
		for(i = 0; i < nfiles; ++i)
		{
			if(marks->is_conflict[i])
			{
				conflicts.nitems = add_to_string_array(&conflicts.items,
						conflicts.nitems, names[i]);
			}
		}

		if(conflicts.nitems > 0 &&
				!prompt_overwrite(conflicts.items, conflicts.nitems))
		{
			const char *suffix = psuffix(conflicts.nitems);
			put_string(error, format_str("%d file%s not overwritten",
						conflicts.nitems, suffix));
			ok = 0;
		}

		free_string_array(conflicts.items, conflicts.nitems);
	}

	return ok;
}

/* Checks that removing existing files that are marked in is_conflict to make
 * place for renamed files doesn't affect other renames.  Returns non-zero if
 * so, otherwise zero is returned along with setting *error. */
static int
check_conflicts(char *files[], char *names[], int len, const char is_conflict[],
		char **error)
{
	const char *const work_dir = flist_get_dir(curr_view);

	int i;
	for(i = 0; i < len; ++i)
	{
		if(!is_conflict[i])
		{
			continue;
		}

		char target[PATH_MAX + 1];
		to_canonic_path(names[i], work_dir, target, sizeof(target));

		int ok = is_overwritable(target, work_dir);

		int j;
		for(j = 0; j < len && ok; ++j)
		{
			char path[PATH_MAX + 1];
			to_canonic_path(files[j], work_dir, path, sizeof(path));
			if(is_in_subtree(path, target, /*include_root=*/0))
			{
				ok = 0;
				break;
			}

			if(j != i && names[j][0] != '\0')
			{
				to_canonic_path(names[j], work_dir, path, sizeof(path));
				if(is_in_subtree(path, target, /*include_root=*/0))
				{
					ok = 0;
					break;
				}
			}
		}

		if(!ok)
		{
			char *escaped = escape_unreadable(names[i]);
			put_string(error, format_str("Can't overwrite \"%s\"", escaped));
			free(escaped);
			return 0;
		}
	}

	return 1;
}

/* Appends files inside of the specified path to the list of the length *len.
 * Returns new list pointer. */
static char **
add_files_to_list(const char base[], const char path[], char *files[], int *len)
{
	DIR *dir;
	struct dirent *dentry;

	char full_path[PATH_MAX + 1];
	to_canonic_path(path, base, full_path, sizeof(full_path));

	if(!is_dir(full_path))
	{
		*len = add_to_string_array(&files, *len, path);
		return files;
	}

	dir = os_opendir(full_path);
	if(dir == NULL)
		return files;

	while((dentry = os_readdir(dir)) != NULL)
	{
		if(!is_builtin_dir(dentry->d_name))
		{
			char subpath[PATH_MAX + 1];
			build_path(subpath, sizeof(subpath), path, dentry->d_name);
			files = add_files_to_list(base, subpath, files, len);
		}
	}

	os_closedir(dir);
	return files;
}

/* Renames files named files in current directory of the view to dst.  is_dup
 * marks elements that are in both lists.  is_conflict marks elements of dst
 * that name existing files which should be overwritten.  Lengths of all lists
 * must be equal to len.  Returns number of renamed files or -1 if renaming
 * wasn't started. */
static int
perform_renaming(view_t *view, char *files[], char is_dup[],
		const char is_conflict[], int len, char *dst[])
{
	char undo_msg[MAX(10 + NAME_MAX, COMMAND_GROUP_INFO_LEN) + 1];
	size_t undo_msg_len;
	int i;
	int renamed = 0;
	char **const orig_names = calloc(len, sizeof(*orig_names));
	const char *const curr_dir = flist_get_dir(view);

	snprintf(undo_msg, sizeof(undo_msg), "rename in %s: ",
			replace_home_part(curr_dir));
	undo_msg_len = strlen(undo_msg);

	for(i = 0; i < len && undo_msg_len < COMMAND_GROUP_INFO_LEN; ++i)
	{
		if(undo_msg[undo_msg_len - 2U] != ':')
		{
			strncat(undo_msg, ", ", sizeof(undo_msg) - undo_msg_len - 1U);
			undo_msg_len = strlen(undo_msg);
		}
		snprintf(undo_msg + undo_msg_len, sizeof(undo_msg) - undo_msg_len,
				"%s to %s", files[i], dst[i]);
		undo_msg_len += strlen(undo_msg + undo_msg_len);
	}

	removed_targets_t removed = {};
	if(remove_targets(curr_dir, dst, is_conflict, len, &removed) != 0)
	{
		curr_stats.save_msg = 1;
		free_string_array(orig_names, len);
		return -1;
	}

	un_group_open(undo_msg);

	/* Stage 1: give files that are in both source and destination lists temporary
	 *          names. */
	for(i = 0; i < len; ++i)
	{
		const char *unique_name;

		if(dst[i][0] == '\0')
			continue;
		if(strcmp(dst[i], files[i]) == 0)
			continue;
		if(!is_dup[i])
			continue;

		unique_name = make_name_unique(files[i]);
		if(fops_mv_file(files[i], curr_dir, unique_name, curr_dir, OP_MOVETMP2, 1,
					NULL) != 0)
		{
			un_group_close();
			if(!un_last_group_empty())
			{
				un_group_undo();
			}
			restore_targets(&removed);
			show_error_msg("Rename", "Failed to perform temporary rename");
			curr_stats.save_msg = 1;
			free_string_array(orig_names, len);
			return 0;
		}
		orig_names[i] = files[i];
		files[i] = strdup(unique_name);
	}

	/* Stage 2: rename all files (including those renamed at Stage 1) to their
	 *          final names. */
	for(i = 0; i < len; ++i)
	{
		if(dst[i][0] == '\0')
			continue;
		if(strcmp(dst[i], files[i]) == 0)
			continue;

		if(fops_mv_file(files[i], curr_dir, dst[i], curr_dir,
				is_dup[i] ? OP_MOVETMP1 : OP_MOVE, 1, NULL) == 0)
		{
			char path[PATH_MAX + 1];
			dir_entry_t *entry;
			const char *const old_name = is_dup[i] ? orig_names[i] : files[i];
			const char *new_name;

			++renamed;

			to_canonic_path(old_name, curr_dir, path, sizeof(path));
			entry = entry_from_path(view, view->dir_entry, view->list_rows, path);
			if(entry == NULL)
			{
				continue;
			}

			new_name = get_last_path_component(dst[i]);

			/* For regular views rename file in internal structures for correct
			 * positioning of cursor after reloading.  For custom views rename to
			 * prevent files from disappearing. */
			fentry_rename(view, entry, new_name);

			if(flist_custom_active(view))
			{
				entry = entry_from_path(view, view->custom.entries,
						view->custom.entry_count, path);
				if(entry != NULL)
				{
					fentry_rename(view, entry, new_name);
				}
			}
		}
	}

	un_group_close();

	/* Bring back replaced files whose renames have failed. */
	restore_targets(&removed);

	free_string_array(orig_names, len);
	return renamed;
}

int
fops_incdec(view_t *view, int k)
{
	size_t names_len = 0;
	char **names = NULL;
	size_t tmp_len = 0;
	char **tmp_names = NULL;
	char undo_msg[COMMAND_GROUP_INFO_LEN];
	dir_entry_t *entry;
	int i;
	int err, nrenames, nrenamed;

	snprintf(undo_msg, sizeof(undo_msg), "<c-a> in %s: ",
			replace_home_part(flist_get_dir(view)));
	fops_append_marked_files(view, undo_msg, NULL);

	entry = NULL;
	while(iter_marked_entries(view, &entry))
	{
		char full_path[PATH_MAX + 1];

		if(strpbrk(entry->name, "0123456789") == NULL)
		{
			entry->marked = 0;
			continue;
		}

		get_full_path_of(entry, sizeof(full_path), full_path);

		names_len = add_to_string_array(&names, names_len, full_path);
		tmp_len = add_to_string_array(&tmp_names, tmp_len,
				make_name_unique(entry->name));
	}

	err = 0;

	entry = NULL;
	while(iter_marked_entries(view, &entry))
	{
		char new_path[PATH_MAX + 1];
		const char *const new_fname = incdec_name(entry->name, k);

		snprintf(new_path, sizeof(new_path), "%s/%s", entry->origin, new_fname);

		/* Skip fops_check_file_rename() for final name that matches one of the
		 * original names. */
		if(is_in_string_array_os(names, names_len, new_path))
		{
			continue;
		}

		char *error = NULL;
		if(fops_check_file_rename(entry->origin, entry->name, new_fname,
					&error) != 0)
		{
			continue;
		}

		ui_sb_err(error);
		free(error);
		err = -1;
		break;
	}

	free_string_array(names, names_len);

	nrenames = 0;
	nrenamed = 0;

	/* Two-step renaming. */
	un_group_open(undo_msg);

	entry = NULL;
	i = 0;
	while(!err && iter_marked_entries(view, &entry))
	{
		const char *const path = entry->origin;
		/* Rename: <original name> -> <temporary name>. */
		if(fops_mv_file(entry->name, path, tmp_names[i++], path, OP_MOVETMP4, 1,
					NULL) != 0)
		{
			err = 1;
			break;
		}
		++nrenames;
	}

	entry = NULL;
	i = 0;
	while(!err && iter_marked_entries(view, &entry))
	{
		const char *const path = entry->origin;
		const char *const new_fname = incdec_name(entry->name, k);
		/* Rename: <temporary name> -> <final name>. */
		if(fops_mv_file(tmp_names[i++], path, new_fname, path, OP_MOVETMP3, 1,
					NULL) != 0)
		{
			err = 1;
			break;
		}
		fentry_rename(view, entry, new_fname);
		++nrenames;
		++nrenamed;
	}

	un_group_close();

	free_string_array(tmp_names, tmp_len);

	if(err)
	{
		if(err > 0 && !un_last_group_empty())
		{
			un_group_undo();
		}
	}

	if(nrenames > 0)
	{
		ui_view_schedule_reload(view);
	}

	if(err > 0)
	{
		ui_sb_err("Rename error");
	}
	else if(err == 0)
	{
		ui_sb_msgf("%d item%s renamed", nrenamed, psuffix(nrenamed));
	}

	return 1;
}

/* Increments/decrements first number in fname k time, if any. Returns pointer
 * to statically allocated buffer. */
TSTATIC const char *
incdec_name(const char fname[], int k)
{
	static char result[NAME_MAX + 1];
	char format[32];
	const char *b;
	int n;

	b = strpbrk(fname, "0123456789");
	if(b == NULL)
	{
		copy_str(result, sizeof(result), fname);
		return result;
	}

	n = 0;
	while(b[n] == '0' && isdigit(b[n + 1]))
	{
		++n;
	}

	if(b != fname && b[-1] == '-')
	{
		--b;
	}

	char *e;
	long long i = strtoll(b, &e, 10);

	if(i + k < 0)
	{
		++n;
	}

	copy_str(result, b - fname + 1, fname);
	snprintf(format, sizeof(format), "%%0%dlld%%s", n + count_digits(i));
	snprintf(result + (b - fname), sizeof(result) - (b - fname), format, i + k,
			e);

	return result;
}

/* Counts number of digits in passed number.  Returns the count. */
static int
count_digits(int number)
{
	int result = 0;
	while(number != 0)
	{
		number /= 10;
		result++;
	}
	return MAX(1, result);
}

int
fops_case(view_t *view, int to_upper)
{
	if(!fops_view_can_be_changed(view))
	{
		return 0;
	}

	strlist_t new_paths = {};
	dir_entry_t *entry = NULL;
	int err = 0;
	while(iter_marked_entries(view, &entry))
	{
		const char *const old_fname = entry->name;
		char new_fname[NAME_MAX + 1];

		/* Ignore too small buffer errors by not caring about part that didn't
		 * fit. */
		if(to_upper)
		{
			(void)str_to_upper(old_fname, new_fname, sizeof(new_fname));
		}
		else
		{
			(void)str_to_lower(old_fname, new_fname, sizeof(new_fname));
		}

		if(schedule_a_rename(entry, new_fname, /*case_change=*/1, &new_paths) != 0)
		{
			err = 1;
			break;
		}
	}

	int save_msg;
	if(err)
	{
		save_msg = 1;
	}
	else
	{
		const char *desc = (to_upper ? "gU" : "gu");
		save_msg = rename_marked(view, desc, NULL, NULL, new_paths.items);
	}

	free_string_array(new_paths.items, new_paths.nitems);

	return save_msg;
}

int
fops_subst(view_t *view, const char pattern[], const char sub[], int ic,
		int glob)
{
	if(!fops_view_can_be_changed(view))
	{
		return 0;
	}

	int cflags;
	if(ic == 0)
	{
		cflags = get_regexp_cflags(pattern);
	}
	else if(ic > 0)
	{
		cflags = REG_EXTENDED | REG_ICASE;
	}
	else
	{
		cflags = REG_EXTENDED;
	}

	regex_t re;
	int err = regexp_compile(&re, pattern, cflags);
	if(err != 0)
	{
		ui_sb_errf("Regexp error: %s", get_regexp_error(err, &re));
		regfree(&re);
		return 1;
	}

	strlist_t new_paths = {};
	dir_entry_t *entry = NULL;
	err = 0;
	while(iter_marked_entries(view, &entry))
	{
		regmatch_t matches[10];
		if(regexec(&re, entry->name, ARRAY_LEN(matches), matches, 0) != 0)
		{
			/* Regexp didn't match. */
			entry->marked = 0;
			continue;
		}

		const char *new_fname;
		if(glob && pattern[0] != '^')
		{
			new_fname = regexp_gsubst(&re, entry->name, sub, matches);
		}
		else
		{
			new_fname = regexp_subst(entry->name, sub, matches, NULL);
		}

		if(schedule_a_rename(entry, new_fname, /*case_change=*/0, &new_paths) != 0)
		{
			err = 1;
			break;
		}
	}

	regfree(&re);

	int save_msg;
	if(err)
	{
		save_msg = 1;
	}
	else
	{
		save_msg = rename_marked(view, "s", pattern, sub, new_paths.items);
	}

	free_string_array(new_paths.items, new_paths.nitems);

	return save_msg;
}

int
fops_tr(view_t *view, const char from[], const char to[])
{
	assert(strlen(from) == strlen(to) && "Lengths don't match.");

	if(!fops_view_can_be_changed(view))
	{
		return 0;
	}

	strlist_t new_paths = {};
	dir_entry_t *entry = NULL;
	int err = 0;
	while(iter_marked_entries(view, &entry))
	{
		const char *new_fname = substitute_tr(entry->name, from, to);
		if(schedule_a_rename(entry, new_fname, /*case_change=*/0, &new_paths) != 0)
		{
			err = 1;
			break;
		}
	}

	int save_msg;
	if(err)
	{
		save_msg = 1;
	}
	else
	{
		save_msg = rename_marked(view, "t", from, to, new_paths.items);
	}

	free_string_array(new_paths.items, new_paths.nitems);

	return save_msg;
}

/* Performs tr-like substitution in the string.  Returns pointer to a statically
 * allocated buffer. */
static const char *
substitute_tr(const char name[], const char pattern[], const char sub[])
{
	static char buf[NAME_MAX + 1];
	char *p = buf;
	while(*name != '\0')
	{
		const char *const t = strchr(pattern, *name);
		if(t != NULL)
			*p++ = sub[t - pattern];
		else
			*p++ = *name;
		++name;
	}
	*p = '\0';
	return buf;
}

/* Evaluates possibility of renaming a file to new_fname.  If everything is
 * fine, appends new name to *new_paths or unmarks an entry if no rename is
 * necessary.  Returns 0 on success, otherwise non-zero is returned and an
 * error message is printed on the status bar. */
static int
schedule_a_rename(dir_entry_t *entry, const char new_fname[], int case_change,
		strlist_t *new_paths)
{
	/* Compare case sensitive strings even on Windows to let user rename file
	 * changing only case of some characters. */
	if(strcmp(entry->name, new_fname) == 0)
	{
		entry->marked = 0;
		return 0;
	}

	char new_path[PATH_MAX + 1];
	build_path(new_path, sizeof(new_path), entry->origin, new_fname);

	if(is_in_string_array(new_paths->items, new_paths->nitems, new_path))
	{
		ui_sb_errf("Name \"%s\" duplicates", new_fname);
		return 1;
	}
	if(new_fname[0] == '\0')
	{
		ui_sb_errf("Destination name of \"%s\" is empty", entry->name);
		return 1;
	}
	if(contains_slash(new_fname))
	{
		ui_sb_errf("Destination name \"%s\" contains slash", new_fname);
		return 1;
	}
	if(path_exists(new_fname, NODEREF))
	{
		/* If we're changing case and target filesystem is case insensitive, this is
		 * not an error condition because the same file can be accessed by
		 * different names, otherwise it is an error. */
		if(!(case_change && !case_sensitive_paths(entry->origin)))
		{
			ui_sb_errf("File \"%s\" already exists", new_fname);
			return 1;
		}
	}

	int new_size =
		add_to_string_array(&new_paths->items, new_paths->nitems, new_path);

	if(new_paths->nitems == new_size)
	{
		show_error_msg("Memory Error", "Unable to allocate enough memory");
		ui_sb_err("Rename operation has failed");
		return 1;
	}

	new_paths->nitems = new_size;
	return 0;
}

/* Renames marked files using corresponding entries of the new_paths array.  lhs
 * and rhs can be NULL to omit their printing (both at the same time).  Returns
 * new value for save_msg flag. */
static int
rename_marked(view_t *view, const char desc[], const char lhs[],
		const char rhs[], char **new_paths)
{
	int i;
	int nrenamed;
	char undo_msg[COMMAND_GROUP_INFO_LEN + 1];
	dir_entry_t *entry;

	if(lhs == NULL && rhs == NULL)
	{
		snprintf(undo_msg, sizeof(undo_msg), "%s in %s: ", desc,
				replace_home_part(flist_get_dir(view)));
	}
	else
	{
		snprintf(undo_msg, sizeof(undo_msg), "%s/%s/%s/ in %s: ", desc, lhs, rhs,
				replace_home_part(flist_get_dir(view)));
	}
	fops_append_marked_files(view, undo_msg, NULL);
	un_group_open(undo_msg);

	nrenamed = 0;
	i = 0;
	entry = NULL;
	while(iter_marked_entries(view, &entry))
	{
		const char *const new_fname = after_last(new_paths[i++], '/');
		if(fops_mv_file(entry->name, entry->origin, new_fname, entry->origin,
					OP_MOVE, 1, NULL) == 0)
		{
			fentry_rename(view, entry, new_fname);
			++nrenamed;
		}
	}

	un_group_close();

	if(nrenamed > 0 && flist_custom_active(view))
	{
		/* Custom views don't have watchers that tell them to reload and redraw a
		 * file list when a change like rename happens, so schedule a redraw.
		 * Paths should have been updated in-place by fentry_rename(). */
		ui_view_schedule_redraw(view);
	}

	ui_sb_msgf("%d item%s renamed", nrenamed, psuffix(nrenamed));
	return 1;
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 : */
