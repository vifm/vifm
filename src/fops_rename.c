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

#include "compat/os.h"
#include "modes/dialogs/msg_dialog.h"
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
#include "undo.h"

/* Auxiliary information about an item of a rename list. */
typedef struct
{
	int idx;                   /* Position in the rename list. */
	int depth;                 /* Number of enclosing directories which are being
	                              renamed as well. */
	dir_entry_t *entry;        /* Corresponding entry of the view or NULL. */
	dir_entry_t *custom_entry; /* Same, but from the full custom list. */
}
rename_item_t;

static void rename_file_cb(const char new_name[], void *arg);
static int complete_filename_only(const char str[], void *arg);
static char ** list_files_to_rename(view_t *view, int recursive, int *len);
static int verify_list(char *files[], int nfiles, char *names[], int nnames,
		char **error, void *data);
static char ** resolve_new_names(char *files[], char *names[], int len);
static char ** add_files_to_list(const char base[], const char path[],
		char *files[], int *len);
static int perform_renaming(view_t *view, char *files[], char is_dup[], int len,
		char *dst[]);
static rename_item_t * make_rename_items(view_t *view, char *files[],
		char *dst[], int len);
static int count_renamed_parents(char *files[], char *dst[], int len, int idx);
static int rename_item_sorter(const void *first, const void *second);
static void update_nested_paths(char *paths[], int len, const char from[],
		const char to[]);
static int is_inside(const char path[], const char dir[]);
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
	dir_entry_t *const curr = get_current_entry(curr_view);
	const char *const fname = curr->name;
	const char *const forigin = curr->origin;

	if(contains_slash(new_name))
	{
		ui_sb_err("Name can not contain slash");
		curr_stats.save_msg = 1;
		return;
	}

	snprintf(new, sizeof(new), "%s%s%s", new_name,
			(rename_file_ext[0] == '\0') ? "" : ".", rename_file_ext);

	char *error = NULL;
	if(fops_check_file_rename(forigin, fname, new, &error) <= 0)
	{
		if(error != NULL)
		{
			show_error_msg("Rename error", error);
			free(error);
		}
		return;
	}

	snprintf(buf, sizeof(buf), "rename in %s: %s to %s",
			replace_home_part(forigin), fname, new);
	un_group_open(buf);
	mv_res = fops_mv_file(fname, forigin, new, forigin, OP_MOVE, 1, NULL);
	un_group_close();
	if(mv_res != 0)
	{
		show_error_msg("Rename Error", "Rename operation failed");
		return;
	}

	/* Rename file in internal structures for correct positioning of cursor after
	 * reloading, as cursor will be positioned on the file with the same name. */
	fentry_rename(curr_view, curr, new);

	ui_view_schedule_reload(curr_view);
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
		ui_sb_msg("0 items renamed");
		return 1;
	}

	char *is_dup = malloc(nfiles);
	if(is_dup == NULL)
	{
		free_string_array(files, nfiles);
		show_error_msg("Memory Error", "Unable to allocate enough memory");
		return 0;
	}

	/* If we weren't given list of new file names, try to obtain it from the
	 * user. */
	const int from_file = (nlines == 0);
	if(from_file)
	{
		list = fops_query_list(nfiles, files, &nlines, 0, &verify_list, is_dup);
	}

	if(nlines == 0)
	{
		ui_sb_msg("0 items renamed");
	}
	else
	{
		char *error_str = NULL;
		/* If external editing was involved, verify_list() was run above. */
		if(from_file ||
				verify_list(files, nfiles, list, nlines, &error_str, is_dup))
		{
			char **dst = resolve_new_names(files, list, nfiles);
			const int renamed = perform_renaming(view, files, is_dup, nfiles, dst);
			if(renamed >= 0)
			{
				ui_sb_msgf("%d item%s renamed", renamed, psuffix(renamed));
			}
			free_string_array(dst, nfiles);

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
	char *is_dup = data;
	memset(is_dup, 0, nfiles);

	if(!fops_is_name_list_ok(nfiles, nnames, names, error))
	{
		return 0;
	}

	/* Different names can turn out to be the same after resolving them, so need
	 * to repeat the check for duplicates. */
	char **dst = resolve_new_names(files, names, nfiles);
	int ok = fops_is_name_list_ok(nfiles, nfiles, dst, error)
	      && fops_is_rename_list_ok(files, is_dup, nfiles, dst, error);

	if(ok)
	{
		int moves = fops_check_moves_on_rename(nfiles, dst, files, error);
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

	free_string_array(dst, nfiles);
	return ok;
}

/* Turns new names into paths that are valid before anything is renamed.  When a
 * directory is renamed along with its contents, new names of the latter can
 * start with the new name of the directory, which gets replaced with the
 * current one.  Returns newly allocated array of length len. */
static char **
resolve_new_names(char *files[], char *names[], int len)
{
	char **const resolved = copy_string_array(names, len);

	int i;
	for(i = 0; i < len; ++i)
	{
		if(!contains_slash(names[i]) || strcmp(names[i], files[i]) == 0)
		{
			continue;
		}

		/* Find the innermost renamed directory. */
		int j;
		int dir = -1;
		size_t dir_len = 0;
		for(j = 0; j < len; ++j)
		{
			if(is_inside(names[i], names[j]) && strlen(names[j]) > dir_len &&
					strcmp(names[j], files[j]) != 0)
			{
				dir = j;
				dir_len = strlen(names[j]);
			}
		}

		if(dir == -1)
		{
			continue;
		}

		char *const path = format_str("%s%s", files[dir], names[i] + dir_len);
		if(path == NULL)
		{
			continue;
		}

		/* Leave the name as is if there will be no such directory: a directory
		 * can't be moved into itself and the rest of the path can't mention old
		 * names. */
		for(j = 0; j < len; ++j)
		{
			if(is_inside(path, files[j]) &&
					(j == i || (strlen(files[j]) > strlen(files[dir]) &&
					            names[j][0] != '\0' &&
					            strcmp(names[j], files[j]) != 0)))
			{
				break;
			}
		}

		if(j < len)
		{
			free(path);
			continue;
		}

		free(resolved[i]);
		resolved[i] = path;
	}

	return resolved;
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
 * marks elements that are in both lists.  Lengths of all lists must be equal to
 * len.  Elements of files and dst are updated in the process.  Returns number
 * of renamed files. */
static int
perform_renaming(view_t *view, char *files[], char is_dup[], int len,
		char *dst[])
{
	char undo_msg[MAX(10 + NAME_MAX, COMMAND_GROUP_INFO_LEN) + 1];
	size_t undo_msg_len;
	int i;
	int renamed = 0;
	const char *const curr_dir = flist_get_dir(view);

	rename_item_t *const items = make_rename_items(view, files, dst, len);
	if(items == NULL)
	{
		show_error_msg("Memory Error", "Unable to allocate enough memory");
		return 0;
	}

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
		if(fops_mv_file(files[i], curr_dir, unique_name, curr_dir,
					items[i].depth > 0 ? OP_MOVETMP4 : OP_MOVETMP2, 1, NULL) != 0)
		{
			un_group_close();
			if(!un_last_group_empty())
			{
				un_group_undo();
			}
			show_error_msg("Rename", "Failed to perform temporary rename");
			curr_stats.save_msg = 1;
			free(items);
			return 0;
		}

		update_nested_paths(files, len, files[i], unique_name);
		update_nested_paths(dst, len, files[i], unique_name);
		replace_string(&files[i], unique_name);
	}

	/* Stage 2: rename all files (including those renamed at Stage 1) to their
	 *          final names.  Directories go before their contents, this way paths
	 *          in the undo list exist after everything is renamed. */
	safe_qsort(items, len, sizeof(*items), &rename_item_sorter);
	int n;
	for(n = 0; n < len; ++n)
	{
		const rename_item_t *const item = &items[n];
		i = item->idx;

		if(dst[i][0] == '\0')
			continue;
		if(strcmp(dst[i], files[i]) == 0)
			continue;

		OPS op = OP_MOVE;
		if(item->depth > 0)
		{
			/* Source path won't exist before redoing rename of the directory. */
			op = OP_MOVETMP3;
		}
		else if(is_dup[i])
		{
			op = OP_MOVETMP1;
		}

		if(fops_mv_file(files[i], curr_dir, dst[i], curr_dir, op, 1, NULL) == 0)
		{
			++renamed;

			update_nested_paths(files, len, files[i], dst[i]);
			update_nested_paths(dst, len, files[i], dst[i]);

			if(item->entry == NULL)
			{
				continue;
			}

			const char *const new_name = get_last_path_component(dst[i]);

			/* For regular views rename file in internal structures for correct
			 * positioning of cursor after reloading.  For custom views rename to
			 * prevent files from disappearing. */
			fentry_rename(view, item->entry, new_name);
			if(item->custom_entry != NULL)
			{
				fentry_rename(view, item->custom_entry, new_name);
			}
		}
	}

	un_group_close();

	free(items);
	return renamed;
}

/* Collects information about items that are about to be renamed.  Entries need
 * to be looked up in advance because renaming of a directory changes paths of
 * its contents.  Returns newly allocated array of length len or NULL on lack of
 * memory. */
static rename_item_t *
make_rename_items(view_t *view, char *files[], char *dst[], int len)
{
	rename_item_t *const items = calloc(len, sizeof(*items));
	if(items == NULL)
	{
		return NULL;
	}

	int i;
	for(i = 0; i < len; ++i)
	{
		char path[PATH_MAX + 1];
		to_canonic_path(files[i], flist_get_dir(view), path, sizeof(path));

		items[i].idx = i;
		items[i].depth = count_renamed_parents(files, dst, len, i);
		items[i].entry = entry_from_path(view, view->dir_entry, view->list_rows,
				path);
		if(flist_custom_active(view))
		{
			items[i].custom_entry = entry_from_path(view, view->custom.entries,
					view->custom.entry_count, path);
		}
	}

	return items;
}

/* Counts directories of the list which are going to be renamed and contain
 * either current or target path of the specified item.  Returns the count. */
static int
count_renamed_parents(char *files[], char *dst[], int len, int idx)
{
	if(!contains_slash(files[idx]) && !contains_slash(dst[idx]))
	{
		return 0;
	}

	int count = 0;
	int i;
	for(i = 0; i < len; ++i)
	{
		if((is_inside(files[idx], files[i]) || is_inside(dst[idx], files[i])) &&
				dst[i][0] != '\0' && strcmp(files[i], dst[i]) != 0)
		{
			++count;
		}
	}
	return count;
}

/* qsort() comparer that puts directories before their contents and otherwise
 * preserves the order.  Returns standard -1, 0, 1 for comparisons. */
static int
rename_item_sorter(const void *first, const void *second)
{
	const rename_item_t *const a = first;
	const rename_item_t *const b = second;
	const int diff = (a->depth != b->depth) ? a->depth - b->depth
	                                        : a->idx - b->idx;
	return (diff > 0) - (diff < 0);
}

/* Updates paths located inside a directory after renaming the directory. */
static void
update_nested_paths(char *paths[], int len, const char from[], const char to[])
{
	int i;
	for(i = 0; i < len; ++i)
	{
		if(is_inside(paths[i], from))
		{
			put_string(&paths[i], format_str("%s%s", to, paths[i] + strlen(from)));
		}
	}
}

/* Checks whether path is located somewhere inside of the dir directory.
 * Returns non-zero if so, otherwise zero is returned. */
static int
is_inside(const char path[], const char dir[])
{
	const size_t len = strlen(dir);
	return len != 0 && strnoscmp(path, dir, len) == 0 && path[len] == '/';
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
			ui_sb_errf("Target \"%s\" already exists", new_fname);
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
