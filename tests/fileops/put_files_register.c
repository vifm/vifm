#include <stic.h>

#include <test-utils.h>

#include "../../src/compat/fs_limits.h"
#include "../../src/modes/dialogs/msg_dialog.h"
#include "../../src/utils/fs.h"
#include "../../src/filelist.h"
#include "../../src/fops_common.h"
#include "../../src/fops_put.h"
#include "../../src/registers.h"

static void append(const char path[]);
static char options_prompt_abort(const custom_prompt_t *details);
static char options_prompt_overwrite_all(const custom_prompt_t *details);

static char *saved_cwd;

SETUP()
{
	saved_cwd = save_cwd();

	regs_init();

	view_setup(&lwin);
	make_abs_path(lwin.curr_dir, sizeof(lwin.curr_dir), SANDBOX_PATH, "to",
			saved_cwd);
	curr_view = NULL;

	create_dir(SANDBOX_PATH "/from");
	create_dir(SANDBOX_PATH "/to");
}

TEARDOWN()
{
	remove_dir(SANDBOX_PATH "/from");
	remove_dir(SANDBOX_PATH "/to");

	view_teardown(&lwin);
	regs_reset();
	restore_cwd(saved_cwd);
	fops_init(NULL, NULL);
}

TEST(moved_files_are_removed_from_register_on_abort)
{
	create_file(SANDBOX_PATH "/from/a");
	create_file(SANDBOX_PATH "/from/b");
	create_file(SANDBOX_PATH "/to/b");
	append("from/a");
	append("from/b");

	fops_init(NULL, &options_prompt_abort);

	/* The second iteration is to check that the register is still usable. */
	int i;
	for(i = 0; i < 2; ++i)
	{
		(void)fops_put(&lwin, /*at=*/-1, /*reg_name=*/'a', /*move=*/1, /*deep=*/0);
		restore_cwd(saved_cwd);
		saved_cwd = save_cwd();

		const reg_t *const reg = regs_find('a');
		assert_int_equal(1, reg->nfiles);
		assert_string_ends_with("/from/b", reg->files[0]);
	}

	remove_file(SANDBOX_PATH "/to/a");
	remove_file(SANDBOX_PATH "/to/b");
	remove_file(SANDBOX_PATH "/from/b");
}

TEST(excluded_files_are_skipped_on_checking_for_clashes)
{
	/* Putting either of from/{a,b} excludes the file inside of it. */
	create_dir(SANDBOX_PATH "/from/a");
	create_dir(SANDBOX_PATH "/from/b");
	create_file(SANDBOX_PATH "/from/a/c");
	create_file(SANDBOX_PATH "/from/b/d");
	create_dir(SANDBOX_PATH "/to/a");
	create_dir(SANDBOX_PATH "/to/b");
	create_dir(SANDBOX_PATH "/to/c");
	create_dir(SANDBOX_PATH "/to/d");
	append("from/a");
	append("from/a/c");
	append("from/b");
	append("from/b/d");

	fops_init(NULL, &options_prompt_overwrite_all);

	(void)fops_put(&lwin, /*at=*/-1, /*reg_name=*/'a', /*move=*/1, /*deep=*/0);
	restore_cwd(saved_cwd);
	saved_cwd = save_cwd();

	assert_int_equal(0, regs_find('a')->nfiles);

	remove_file(SANDBOX_PATH "/to/a/c");
	remove_file(SANDBOX_PATH "/to/b/d");
	remove_dir(SANDBOX_PATH "/to/a");
	remove_dir(SANDBOX_PATH "/to/b");
	remove_dir(SANDBOX_PATH "/to/c");
	remove_dir(SANDBOX_PATH "/to/d");
}

/* Appends path relative to the sandbox to a register. */
static void
append(const char path[])
{
	char full_path[PATH_MAX + 1];
	make_abs_path(full_path, sizeof(full_path), SANDBOX_PATH, path, saved_cwd);
	assert_success(regs_append('a', full_path));
}

static char
options_prompt_abort(const custom_prompt_t *details)
{
	return '\x03';
}

static char
options_prompt_overwrite_all(const custom_prompt_t *details)
{
	return 'O';
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 : */
