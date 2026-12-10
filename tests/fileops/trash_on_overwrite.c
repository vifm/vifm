#include <stic.h>

#include <sys/stat.h> /* chmod() */
#include <stdlib.h> /* free() */
#include <unistd.h> /* chdir() */

#include <test-utils.h>

#include "../../src/cfg/config.h"
#include "../../src/compat/fs_limits.h"
#include "../../src/modes/dialogs/msg_dialog.h"
#include "../../src/modes/wk.h"
#include "../../src/ui/cancellation.h"
#include "../../src/utils/fs.h"
#include "../../src/utils/path.h"
#include "../../src/utils/str.h"
#include "../../src/filelist.h"
#include "../../src/flist_pos.h"
#include "../../src/fops_common.h"
#include "../../src/fops_cpmv.h"
#include "../../src/fops_put.h"
#include "../../src/fops_rename.h"
#include "../../src/ops.h"
#include "../../src/registers.h"
#include "../../src/ui/statusbar.h"
#include "../../src/trash.h"

static void put_file(int move);
static void check_merge(int move);
static void contents_is(const char path[], const char contents[]);
static void line_prompt_a(const char prompt[], const char filename[],
		fo_prompt_cb cb, void *cb_arg, fo_complete_cmd_func complete);
static void line_prompt_dotdot(const char prompt[], const char filename[],
		fo_prompt_cb cb, void *cb_arg, fo_complete_cmd_func complete);
static char prompt_overwrite(const custom_prompt_t *details);
static char prompt_overwrite_then_abort(const custom_prompt_t *details);
static char prompt_merge(const custom_prompt_t *details);
static char prompt_abort(const custom_prompt_t *details);

static char *saved_cwd;
static char trash_dir[PATH_MAX + 1];
static int prompt_count;
static int saved_use_trash;
static int saved_use_system_calls;

SETUP()
{
	saved_cwd = save_cwd();

	regs_init();

	saved_use_trash = cfg.use_trash;
	saved_use_system_calls = cfg.use_system_calls;
	cfg.use_trash = 1;
	cfg.trash_on_overwrite = 1;

	make_abs_path(trash_dir, sizeof(trash_dir), SANDBOX_PATH, "trash",
			saved_cwd);
	assert_success(trash_set_specs(trash_dir));

	create_dir(SANDBOX_PATH "/src");
	create_dir(SANDBOX_PATH "/dst");

	view_setup(&lwin);
	lwin.sort[0] = SK_BY_NAME;
	make_abs_path(lwin.curr_dir, sizeof(lwin.curr_dir), SANDBOX_PATH, "dst",
			saved_cwd);

	view_setup(&rwin);
	make_abs_path(rwin.curr_dir, sizeof(rwin.curr_dir), SANDBOX_PATH, "dst",
			saved_cwd);

	curr_view = &lwin;
	other_view = &rwin;

	prompt_count = 0;
}

TEARDOWN()
{
	view_teardown(&lwin);
	view_teardown(&rwin);
	restore_cwd(saved_cwd);
	fops_init(NULL, NULL);

	trash_empty(trash_dir);
	wait_for_bg();
	/* Drop entries of files that were removed by tests. */
	trash_prune_dead_entries();
	remove_dir(SANDBOX_PATH "/trash");
	regs_reset();

	remove_dir(SANDBOX_PATH "/src");
	remove_dir(SANDBOX_PATH "/dst");

	cfg.use_trash = saved_use_trash;
	cfg.use_system_calls = saved_use_system_calls;
	cfg.trash_on_overwrite = 0;
}

TEST(put_copy_trashes_overwritten_file)
{
	put_file(/*move=*/0);
	remove_file(SANDBOX_PATH "/src/a");
}

TEST(put_move_trashes_overwritten_file)
{
	put_file(/*move=*/1);
	no_remove_file(SANDBOX_PATH "/src/a");
}

TEST(put_copy_trashes_overwritten_file_without_syscalls, IF(not_windows))
{
	cfg.use_system_calls = 0;
	put_file(/*move=*/0);
	remove_file(SANDBOX_PATH "/src/a");
}

TEST(put_move_trashes_overwritten_file_without_syscalls, IF(not_windows))
{
	cfg.use_system_calls = 0;
	put_file(/*move=*/1);
	no_remove_file(SANDBOX_PATH "/src/a");
}

TEST(put_removes_overwritten_file_if_option_is_off)
{
	cfg.trash_on_overwrite = 0;

	make_file(SANDBOX_PATH "/src/a", "new\n");
	make_file(SANDBOX_PATH "/dst/a", "old\n");

	char path[PATH_MAX + 1];
	make_abs_path(path, sizeof(path), SANDBOX_PATH, "src/a", saved_cwd);
	assert_success(regs_append('a', path));

	fops_init(&line_prompt_a, &prompt_overwrite);
	(void)fops_put(&lwin, -1, 'a', /*move=*/0, /*deep=*/0);
	restore_cwd(saved_cwd);
	saved_cwd = save_cwd();

	contents_is(SANDBOX_PATH "/dst/a", "new");
	assert_false(path_exists(SANDBOX_PATH "/trash/000_a", NODEREF));
	assert_int_equal(0, trash_list_size);

	remove_file(SANDBOX_PATH "/src/a");
	remove_file(SANDBOX_PATH "/dst/a");
}

TEST(put_removes_overwritten_file_if_trash_is_off)
{
	cfg.use_trash = 0;

	make_file(SANDBOX_PATH "/src/a", "new\n");
	make_file(SANDBOX_PATH "/dst/a", "old\n");

	char path[PATH_MAX + 1];
	make_abs_path(path, sizeof(path), SANDBOX_PATH, "src/a", saved_cwd);
	assert_success(regs_append('a', path));

	fops_init(&line_prompt_a, &prompt_overwrite);
	(void)fops_put(&lwin, -1, 'a', /*move=*/0, /*deep=*/0);
	restore_cwd(saved_cwd);
	saved_cwd = save_cwd();

	contents_is(SANDBOX_PATH "/dst/a", "new");
	assert_false(path_exists(SANDBOX_PATH "/trash/000_a", NODEREF));

	remove_file(SANDBOX_PATH "/src/a");
	remove_file(SANDBOX_PATH "/dst/a");
}

TEST(put_trashes_overwritten_directory)
{
	create_dir(SANDBOX_PATH "/src/dir");
	make_file(SANDBOX_PATH "/src/dir/new", "new\n");
	create_dir(SANDBOX_PATH "/dst/dir");
	make_file(SANDBOX_PATH "/dst/dir/old", "old\n");

	char path[PATH_MAX + 1];
	make_abs_path(path, sizeof(path), SANDBOX_PATH, "src/dir", saved_cwd);
	assert_success(regs_append('a', path));

	fops_init(&line_prompt_a, &prompt_overwrite);
	(void)fops_put(&lwin, -1, 'a', /*move=*/1, /*deep=*/0);
	restore_cwd(saved_cwd);
	saved_cwd = save_cwd();

	contents_is(SANDBOX_PATH "/dst/dir/new", "new");
	assert_false(path_exists(SANDBOX_PATH "/dst/dir/old", NODEREF));
	contents_is(SANDBOX_PATH "/trash/000_dir/old", "old");

	remove_file(SANDBOX_PATH "/dst/dir/new");
	remove_dir(SANDBOX_PATH "/dst/dir");
}

TEST(merging_copy_trashes_overwritten_files)
{
	check_merge(/*move=*/0);
}

TEST(merging_move_trashes_overwritten_files)
{
	check_merge(/*move=*/1);
}

TEST(merging_copy_trashes_overwritten_files_without_syscalls, IF(not_windows))
{
	cfg.use_system_calls = 0;
	check_merge(/*move=*/0);
}

TEST(merging_move_trashes_overwritten_files_without_syscalls, IF(not_windows))
{
	cfg.use_system_calls = 0;
	check_merge(/*move=*/1);
}

TEST(failed_put_restores_overwritten_file, IF(regular_unix_user))
{
	for(cfg.use_system_calls = 0; cfg.use_system_calls < 2;
			++cfg.use_system_calls)
	{
		make_file(SANDBOX_PATH "/src/a", "new\n");
		make_file(SANDBOX_PATH "/dst/a", "old\n");
		assert_success(chmod(SANDBOX_PATH "/src/a", 0000));

		char path[PATH_MAX + 1];
		make_abs_path(path, sizeof(path), SANDBOX_PATH, "src/a", saved_cwd);
		assert_success(regs_append('a', path));

		prompt_count = 0;
		fops_init(&line_prompt_a, &prompt_overwrite_then_abort);
		(void)fops_put(&lwin, -1, 'a', /*move=*/0, /*deep=*/0);
		restore_cwd(saved_cwd);
		saved_cwd = save_cwd();

		contents_is(SANDBOX_PATH "/dst/a", "old");
		assert_false(path_exists(SANDBOX_PATH "/trash/000_a", NODEREF));
		assert_int_equal(0, trash_list_size);

		assert_success(chmod(SANDBOX_PATH "/src/a", 0600));
		remove_file(SANDBOX_PATH "/src/a");
		remove_file(SANDBOX_PATH "/dst/a");
		regs_clear('a');
	}
}

TEST(failure_to_trash_prevents_overwrite)
{
	make_file(SANDBOX_PATH "/src/a", "new\n");
	make_file(SANDBOX_PATH "/trash/a", "old\n");

	/* Files inside trash can't be trashed. */
	copy_str(lwin.curr_dir, sizeof(lwin.curr_dir), trash_dir);

	char path[PATH_MAX + 1];
	make_abs_path(path, sizeof(path), SANDBOX_PATH, "src/a", saved_cwd);
	assert_success(regs_append('a', path));

	fops_init(&line_prompt_a, &prompt_overwrite);
	(void)fops_put(&lwin, -1, 'a', /*move=*/0, /*deep=*/0);
	restore_cwd(saved_cwd);
	saved_cwd = save_cwd();

	contents_is(SANDBOX_PATH "/trash/a", "old");

	remove_file(SANDBOX_PATH "/src/a");
}

TEST(trashed_file_is_restored_after_cancellation)
{
	for(cfg.use_system_calls = 0; cfg.use_system_calls < 2;
			++cfg.use_system_calls)
	{
		char path[PATH_MAX + 1];
		make_abs_path(path, sizeof(path), SANDBOX_PATH, "dst/a", saved_cwd);
		make_file(path, "old\n");

		char *const trashed = ops_trash_file(NULL, path);
		assert_non_null(trashed);
		assert_false(path_exists(path, NODEREF));

		/* Cancelled operation leaves cancellation request active, restoring must
		 * not be affected by it. */
		ui_cancellation_push_on();
		ui_cancellation_request();
		ui_cancellation_disable();

		ops_untrash_file(NULL, path, trashed);

		assert_true(ui_cancellation_requested());
		ui_cancellation_pop();

		contents_is(path, "old");
		assert_false(path_exists(trashed, NODEREF));

		free(trashed);
		remove_file(path);
	}
}

TEST(forced_cpmv_trashes_overwritten_files)
{
	int move;
	for(move = 0; move < 2; ++move)
	{
		make_file(SANDBOX_PATH "/src/a", "new\n");
		make_file(SANDBOX_PATH "/dst/a", "old\n");

		make_abs_path(lwin.curr_dir, sizeof(lwin.curr_dir), SANDBOX_PATH, "src",
				saved_cwd);
		populate_dir_list(&lwin, /*reload=*/0);
		lwin.dir_entry[0].marked = 1;

		(void)fops_cpmv(&lwin, NULL, 0, move ? CMLO_MOVE : CMLO_COPY,
				CMLF_FORCE);

		char orig[PATH_MAX + 1], trashed[PATH_MAX + 1];
		make_abs_path(orig, sizeof(orig), SANDBOX_PATH, "dst/a", saved_cwd);
		make_abs_path(trashed, sizeof(trashed), SANDBOX_PATH, "trash/000_a",
				saved_cwd);
		assert_true(trash_has_entry(orig, trashed));

		contents_is(SANDBOX_PATH "/dst/a", "new");
		contents_is(SANDBOX_PATH "/trash/000_a", "old");

		assert_int_equal(!move, path_exists(SANDBOX_PATH "/src/a", NODEREF));
		if(!move)
		{
			remove_file(SANDBOX_PATH "/src/a");
		}
		remove_file(SANDBOX_PATH "/dst/a");
		remove_file(SANDBOX_PATH "/trash/000_a");
		trash_prune_dead_entries();
	}
}

TEST(forced_cpmv_in_bg_trashes_overwritten_files)
{
	int move;
	for(move = 0; move < 2; ++move)
	{
		make_file(SANDBOX_PATH "/src/a", "new\n");
		make_file(SANDBOX_PATH "/dst/a", "old\n");

		make_abs_path(lwin.curr_dir, sizeof(lwin.curr_dir), SANDBOX_PATH, "src",
				saved_cwd);
		populate_dir_list(&lwin, /*reload=*/0);
		lwin.dir_entry[0].marked = 1;

		(void)fops_cpmv_bg(&lwin, NULL, 0, move, CMLF_FORCE);
		wait_for_bg();

		/* Background operations don't register files in trash. */
		assert_int_equal(0, trash_list_size);

		contents_is(SANDBOX_PATH "/dst/a", "new");
		contents_is(SANDBOX_PATH "/trash/000_a", "old");

		assert_int_equal(!move, path_exists(SANDBOX_PATH "/src/a", NODEREF));
		if(!move)
		{
			remove_file(SANDBOX_PATH "/src/a");
		}
		remove_file(SANDBOX_PATH "/dst/a");
		remove_file(SANDBOX_PATH "/trash/000_a");
	}
}

TEST(forced_cpmv_removes_overwritten_files_if_option_is_off)
{
	cfg.trash_on_overwrite = 0;

	make_file(SANDBOX_PATH "/src/a", "new\n");
	make_file(SANDBOX_PATH "/dst/a", "old\n");

	make_abs_path(lwin.curr_dir, sizeof(lwin.curr_dir), SANDBOX_PATH, "src",
			saved_cwd);
	populate_dir_list(&lwin, /*reload=*/0);
	lwin.dir_entry[0].marked = 1;

	(void)fops_cpmv(&lwin, NULL, 0, CMLO_COPY, CMLF_FORCE);

	contents_is(SANDBOX_PATH "/dst/a", "new");
	assert_false(path_exists(SANDBOX_PATH "/trash/000_a", NODEREF));

	remove_file(SANDBOX_PATH "/src/a");
	remove_file(SANDBOX_PATH "/dst/a");
}

TEST(rename_can_overwrite_existing_file)
{
	make_file(SANDBOX_PATH "/dst/a", "old\n");
	make_file(SANDBOX_PATH "/dst/b", "new\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.list_pos = fpos_find_by_name(&lwin, "b");

	fops_init(&line_prompt_a, &prompt_overwrite);
	fops_rename_current(&lwin, /*name_only=*/0);

	char orig[PATH_MAX + 1], trashed[PATH_MAX + 1];
	make_abs_path(orig, sizeof(orig), SANDBOX_PATH, "dst/a", saved_cwd);
	make_abs_path(trashed, sizeof(trashed), SANDBOX_PATH, "trash/000_a",
			saved_cwd);
	assert_true(trash_has_entry(orig, trashed));

	assert_false(path_exists(SANDBOX_PATH "/dst/b", NODEREF));
	contents_is(SANDBOX_PATH "/dst/a", "new");
	contents_is(SANDBOX_PATH "/trash/000_a", "old");

	remove_file(SANDBOX_PATH "/dst/a");
	remove_file(SANDBOX_PATH "/trash/000_a");
}

TEST(rename_overwrite_does_not_depend_on_trashonoverwrite)
{
	cfg.trash_on_overwrite = 0;

	make_file(SANDBOX_PATH "/dst/a", "old\n");
	make_file(SANDBOX_PATH "/dst/b", "new\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.list_pos = fpos_find_by_name(&lwin, "b");

	fops_init(&line_prompt_a, &prompt_overwrite);
	fops_rename_current(&lwin, /*name_only=*/0);

	contents_is(SANDBOX_PATH "/dst/a", "new");
	contents_is(SANDBOX_PATH "/trash/000_a", "old");

	remove_file(SANDBOX_PATH "/dst/a");
	remove_file(SANDBOX_PATH "/trash/000_a");
}

TEST(rename_overwrite_removes_file_if_trash_is_off)
{
	cfg.use_trash = 0;

	make_file(SANDBOX_PATH "/dst/a", "old\n");
	make_file(SANDBOX_PATH "/dst/b", "new\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.list_pos = fpos_find_by_name(&lwin, "b");

	fops_init(&line_prompt_a, &prompt_overwrite);
	fops_rename_current(&lwin, /*name_only=*/0);

	assert_false(path_exists(SANDBOX_PATH "/dst/b", NODEREF));
	assert_false(path_exists(SANDBOX_PATH "/trash/000_a", NODEREF));
	contents_is(SANDBOX_PATH "/dst/a", "new");

	remove_file(SANDBOX_PATH "/dst/a");
}

TEST(rename_conflict_can_be_aborted)
{
	make_file(SANDBOX_PATH "/dst/a", "old\n");
	make_file(SANDBOX_PATH "/dst/b", "new\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.list_pos = fpos_find_by_name(&lwin, "b");

	fops_init(&line_prompt_a, &prompt_abort);
	fops_rename_current(&lwin, /*name_only=*/0);
	assert_int_equal(1, prompt_count);

	contents_is(SANDBOX_PATH "/dst/a", "old");
	contents_is(SANDBOX_PATH "/dst/b", "new");
	assert_false(path_exists(SANDBOX_PATH "/trash/000_a", NODEREF));

	remove_file(SANDBOX_PATH "/dst/a");
	remove_file(SANDBOX_PATH "/dst/b");
}

TEST(rename_refuses_to_overwrite_parent_directory)
{
	make_file(SANDBOX_PATH "/dst/b", "new\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.list_pos = fpos_find_by_name(&lwin, "b");

	fops_init(&line_prompt_dotdot, &prompt_overwrite);
	fops_rename_current(&lwin, /*name_only=*/0);
	assert_int_equal(0, prompt_count);

	contents_is(SANDBOX_PATH "/dst/b", "new");
	assert_false(path_exists(SANDBOX_PATH "/trash/000_dst", NODEREF));

	remove_file(SANDBOX_PATH "/dst/b");
}

TEST(rename_list_can_overwrite_existing_files)
{
	make_file(SANDBOX_PATH "/dst/a", "old a\n");
	make_file(SANDBOX_PATH "/dst/b", "old b\n");
	make_file(SANDBOX_PATH "/dst/c", "new a\n");
	make_file(SANDBOX_PATH "/dst/d", "new b\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.dir_entry[fpos_find_by_name(&lwin, "c")].marked = 1;
	lwin.dir_entry[fpos_find_by_name(&lwin, "d")].marked = 1;

	char a[] = "a", b[] = "b";
	char *names[] = { a, b };

	fops_init(&line_prompt_a, &prompt_overwrite);
	ui_sb_msg("");
	(void)fops_rename(&lwin, names, /*nlines=*/2, /*recursive=*/0);
	assert_string_equal("2 items renamed", ui_sb_last());
	assert_int_equal(1, prompt_count);

	char orig[PATH_MAX + 1], trashed[PATH_MAX + 1];
	make_abs_path(orig, sizeof(orig), SANDBOX_PATH, "dst/a", saved_cwd);
	make_abs_path(trashed, sizeof(trashed), SANDBOX_PATH, "trash/000_a",
			saved_cwd);
	assert_true(trash_has_entry(orig, trashed));

	assert_false(path_exists(SANDBOX_PATH "/dst/c", NODEREF));
	assert_false(path_exists(SANDBOX_PATH "/dst/d", NODEREF));
	contents_is(SANDBOX_PATH "/dst/a", "new a");
	contents_is(SANDBOX_PATH "/dst/b", "new b");
	contents_is(SANDBOX_PATH "/trash/000_a", "old a");
	contents_is(SANDBOX_PATH "/trash/000_b", "old b");

	remove_file(SANDBOX_PATH "/dst/a");
	remove_file(SANDBOX_PATH "/dst/b");
	remove_file(SANDBOX_PATH "/trash/000_a");
	remove_file(SANDBOX_PATH "/trash/000_b");
}

TEST(rename_list_overwrite_works_with_interdependent_renames)
{
	make_file(SANDBOX_PATH "/dst/a", "a\n");
	make_file(SANDBOX_PATH "/dst/b", "b\n");
	make_file(SANDBOX_PATH "/dst/c", "c\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.dir_entry[fpos_find_by_name(&lwin, "a")].marked = 1;
	lwin.dir_entry[fpos_find_by_name(&lwin, "b")].marked = 1;

	/* a -> b is a rename of a renamed file, b -> c overwrites c. */
	char b[] = "b", c[] = "c";
	char *names[] = { b, c };

	fops_init(&line_prompt_a, &prompt_overwrite);
	(void)fops_rename(&lwin, names, /*nlines=*/2, /*recursive=*/0);
	assert_int_equal(1, prompt_count);

	assert_false(path_exists(SANDBOX_PATH "/dst/a", NODEREF));
	contents_is(SANDBOX_PATH "/dst/b", "a");
	contents_is(SANDBOX_PATH "/dst/c", "b");
	contents_is(SANDBOX_PATH "/trash/000_c", "c");

	remove_file(SANDBOX_PATH "/dst/b");
	remove_file(SANDBOX_PATH "/dst/c");
	remove_file(SANDBOX_PATH "/trash/000_c");
}

TEST(rename_list_overwrite_removes_file_if_trash_is_off)
{
	cfg.use_trash = 0;

	make_file(SANDBOX_PATH "/dst/a", "old\n");
	make_file(SANDBOX_PATH "/dst/b", "new\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.dir_entry[fpos_find_by_name(&lwin, "b")].marked = 1;

	char a[] = "a";
	char *names[] = { a };

	fops_init(&line_prompt_a, &prompt_overwrite);
	(void)fops_rename(&lwin, names, /*nlines=*/1, /*recursive=*/0);

	assert_false(path_exists(SANDBOX_PATH "/dst/b", NODEREF));
	assert_false(path_exists(SANDBOX_PATH "/trash/000_a", NODEREF));
	contents_is(SANDBOX_PATH "/dst/a", "new");

	remove_file(SANDBOX_PATH "/dst/a");
}

TEST(rename_list_conflict_can_be_aborted)
{
	make_file(SANDBOX_PATH "/dst/a", "old\n");
	make_file(SANDBOX_PATH "/dst/b", "new\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.dir_entry[fpos_find_by_name(&lwin, "b")].marked = 1;

	char a[] = "a";
	char *names[] = { a };

	fops_init(&line_prompt_a, &prompt_abort);
	ui_sb_msg("");
	(void)fops_rename(&lwin, names, /*nlines=*/1, /*recursive=*/0);
	assert_string_equal("1 file not overwritten", ui_sb_last());
	assert_int_equal(1, prompt_count);

	contents_is(SANDBOX_PATH "/dst/a", "old");
	contents_is(SANDBOX_PATH "/dst/b", "new");
	assert_false(path_exists(SANDBOX_PATH "/trash/000_a", NODEREF));

	remove_file(SANDBOX_PATH "/dst/a");
	remove_file(SANDBOX_PATH "/dst/b");
}

TEST(rename_list_refuses_to_overwrite_parent_of_renamed_file)
{
	create_dir(SANDBOX_PATH "/dst/dir");
	make_file(SANDBOX_PATH "/dst/dir/file", "file\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.dir_entry[fpos_find_by_name(&lwin, "dir")].marked = 1;

	char dir[] = "dir";
	char *names[] = { dir };

	fops_init(&line_prompt_a, &prompt_overwrite);
	ui_sb_msg("");
	(void)fops_rename(&lwin, names, /*nlines=*/1, /*recursive=*/1);
	assert_string_equal("Can't overwrite \"dir\"", ui_sb_last());
	assert_int_equal(0, prompt_count);

	contents_is(SANDBOX_PATH "/dst/dir/file", "file");
	assert_false(path_exists(SANDBOX_PATH "/trash/000_dir", NODEREF));

	remove_file(SANDBOX_PATH "/dst/dir/file");
	remove_dir(SANDBOX_PATH "/dst/dir");
}

TEST(rename_list_refuses_to_overwrite_parent_of_target)
{
	create_dir(SANDBOX_PATH "/dst/dir");
	make_file(SANDBOX_PATH "/dst/a", "a\n");
	make_file(SANDBOX_PATH "/dst/b", "b\n");

	populate_dir_list(&lwin, /*reload=*/0);
	lwin.dir_entry[fpos_find_by_name(&lwin, "a")].marked = 1;
	lwin.dir_entry[fpos_find_by_name(&lwin, "b")].marked = 1;

	char dir[] = "dir", dir_b[] = "dir/b";
	char *names[] = { dir, dir_b };

	fops_init(&line_prompt_a, &prompt_overwrite);
	ui_sb_msg("");
	(void)fops_rename(&lwin, names, /*nlines=*/2, /*recursive=*/0);
	assert_string_equal("Can't overwrite \"dir\"", ui_sb_last());
	assert_int_equal(0, prompt_count);

	assert_true(is_dir(SANDBOX_PATH "/dst/dir"));
	contents_is(SANDBOX_PATH "/dst/a", "a");
	contents_is(SANDBOX_PATH "/dst/b", "b");

	remove_file(SANDBOX_PATH "/dst/a");
	remove_file(SANDBOX_PATH "/dst/b");
	remove_dir(SANDBOX_PATH "/dst/dir");
}

/* Puts src/a over dst/a choosing to overwrite and checks the result. */
static void
put_file(int move)
{
	make_file(SANDBOX_PATH "/src/a", "new\n");
	make_file(SANDBOX_PATH "/dst/a", "old\n");

	char path[PATH_MAX + 1];
	make_abs_path(path, sizeof(path), SANDBOX_PATH, "src/a", saved_cwd);
	assert_success(regs_append('a', path));

	fops_init(&line_prompt_a, &prompt_overwrite);
	(void)fops_put(&lwin, -1, 'a', move, /*deep=*/0);
	restore_cwd(saved_cwd);
	saved_cwd = save_cwd();

	char orig[PATH_MAX + 1], trashed[PATH_MAX + 1];
	make_abs_path(orig, sizeof(orig), SANDBOX_PATH, "dst/a", saved_cwd);
	make_abs_path(trashed, sizeof(trashed), SANDBOX_PATH, "trash/000_a",
			saved_cwd);
	assert_true(trash_has_entry(orig, trashed));

	contents_is(SANDBOX_PATH "/dst/a", "new");
	contents_is(SANDBOX_PATH "/trash/000_a", "old");

	remove_file(SANDBOX_PATH "/dst/a");
	remove_file(SANDBOX_PATH "/trash/000_a");
}

/* Puts src/dir into dst/ merging it with dst/dir and checks the result. */
static void
check_merge(int move)
{
	create_dir(SANDBOX_PATH "/src/dir");
	make_file(SANDBOX_PATH "/src/dir/file", "new\n");
	make_file(SANDBOX_PATH "/src/dir/added", "added\n");
	create_dir(SANDBOX_PATH "/dst/dir");
	make_file(SANDBOX_PATH "/dst/dir/file", "old\n");
	make_file(SANDBOX_PATH "/dst/dir/kept", "kept\n");

	char path[PATH_MAX + 1];
	make_abs_path(path, sizeof(path), SANDBOX_PATH, "src/dir", saved_cwd);
	assert_success(regs_append('a', path));

	fops_init(&line_prompt_a, &prompt_merge);
	(void)fops_put(&lwin, -1, 'a', move, /*deep=*/0);
	restore_cwd(saved_cwd);
	saved_cwd = save_cwd();

	char orig[PATH_MAX + 1], trashed[PATH_MAX + 1];
	make_abs_path(orig, sizeof(orig), SANDBOX_PATH, "dst/dir/file", saved_cwd);
	make_abs_path(trashed, sizeof(trashed), SANDBOX_PATH, "trash/000_file",
			saved_cwd);
	assert_true(trash_has_entry(orig, trashed));

	contents_is(SANDBOX_PATH "/dst/dir/file", "new");
	contents_is(SANDBOX_PATH "/dst/dir/added", "added");
	contents_is(SANDBOX_PATH "/dst/dir/kept", "kept");
	contents_is(SANDBOX_PATH "/trash/000_file", "old");

	if(move)
	{
		assert_false(path_exists(SANDBOX_PATH "/src/dir", NODEREF));
	}
	else
	{
		remove_file(SANDBOX_PATH "/src/dir/file");
		remove_file(SANDBOX_PATH "/src/dir/added");
		remove_dir(SANDBOX_PATH "/src/dir");
	}

	remove_file(SANDBOX_PATH "/dst/dir/file");
	remove_file(SANDBOX_PATH "/dst/dir/added");
	remove_file(SANDBOX_PATH "/dst/dir/kept");
	remove_dir(SANDBOX_PATH "/dst/dir");
	remove_file(SANDBOX_PATH "/trash/000_file");
}

/* Checks that file consists of a single line with specified contents. */
static void
contents_is(const char path[], const char contents[])
{
	const char *lines[] = { contents };
	file_is(path, lines, 1);
}

static void
line_prompt_a(const char prompt[], const char filename[], fo_prompt_cb cb,
		void *cb_arg, fo_complete_cmd_func complete)
{
	cb("a", cb_arg);
}

static void
line_prompt_dotdot(const char prompt[], const char filename[], fo_prompt_cb cb,
		void *cb_arg, fo_complete_cmd_func complete)
{
	cb("..", cb_arg);
}

static char
prompt_overwrite(const custom_prompt_t *details)
{
	++prompt_count;
	return 'o';
}

static char
prompt_overwrite_then_abort(const custom_prompt_t *details)
{
	/* Second prompt is about an error. */
	return (prompt_count++ == 0 ? 'o' : 'a');
}

static char
prompt_merge(const custom_prompt_t *details)
{
	/* Following prompts are confirmations of overwrites. */
	return (prompt_count++ == 0 ? 'm' : 'y');
}

static char
prompt_abort(const custom_prompt_t *details)
{
	++prompt_count;
	return NC_C_c;
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 filetype=c : */
