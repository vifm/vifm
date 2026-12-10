#include <stic.h>

#include <stdio.h> /* rename() snprintf() */
#include <string.h> /* strcpy() */

#include <test-utils.h>

#include "../../src/compat/fs_limits.h"
#include "../../src/io/ior.h"
#include "../../src/utils/fs.h"

#include "utils.h"

static int move_aside_hook(void *arg, const char path[],
		const io_cancellation_t *cancellation);
static int failing_hook(void *arg, const char path[],
		const io_cancellation_t *cancellation);
static int deny_overwrite(io_args_t *args, const char src[], const char dst[]);

static int hook_called;
static char hook_path[PATH_MAX + 1];

SETUP()
{
	hook_called = 0;
	hook_path[0] = '\0';
}

TEST(hook_is_not_called_without_conflicts)
{
	io_args_t args = {
		.arg1.src = TEST_DATA_PATH "/read/two-lines",
		.arg2.dst = SANDBOX_PATH "/two-lines",
		.arg3.crs = IO_CRS_REPLACE_FILES,

		.overwrite = { .hook = &move_aside_hook },
	};
	ioe_errlst_init(&args.result.errors);

	assert_int_equal(IO_RES_SUCCEEDED, ior_cp(&args));
	assert_int_equal(0, args.result.errors.error_count);
	assert_int_equal(0, hook_called);

	delete_file(SANDBOX_PATH "/two-lines");
}

TEST(hook_is_called_on_file_copy)
{
	create_empty_file(SANDBOX_PATH "/file");

	io_args_t args = {
		.arg1.src = TEST_DATA_PATH "/read/two-lines",
		.arg2.dst = SANDBOX_PATH "/file",
		.arg3.crs = IO_CRS_REPLACE_FILES,

		.overwrite = { .hook = &move_aside_hook },
	};
	ioe_errlst_init(&args.result.errors);

	assert_int_equal(IO_RES_SUCCEEDED, ior_cp(&args));
	assert_int_equal(0, args.result.errors.error_count);
	assert_int_equal(1, hook_called);
	assert_string_equal(SANDBOX_PATH "/file", hook_path);

	assert_int_equal(0, get_file_size(SANDBOX_PATH "/file.bak"));
	assert_true(get_file_size(SANDBOX_PATH "/file") > 0);

	delete_file(SANDBOX_PATH "/file");
	delete_file(SANDBOX_PATH "/file.bak");
}

TEST(hook_is_called_on_merging_copy)
{
	create_empty_dir(SANDBOX_PATH "/from");
	make_file(SANDBOX_PATH "/from/file", "from");
	make_file(SANDBOX_PATH "/from/new", "new");

	create_empty_dir(SANDBOX_PATH "/to");
	create_empty_file(SANDBOX_PATH "/to/file");

	io_args_t args = {
		.arg1.src = SANDBOX_PATH "/from",
		.arg2.dst = SANDBOX_PATH "/to",
		.arg3.crs = IO_CRS_REPLACE_FILES,

		.overwrite = { .hook = &move_aside_hook },
	};
	ioe_errlst_init(&args.result.errors);

	assert_int_equal(IO_RES_SUCCEEDED, ior_cp(&args));
	assert_int_equal(0, args.result.errors.error_count);
	assert_int_equal(1, hook_called);
	assert_string_equal(SANDBOX_PATH "/to/file", hook_path);

	assert_int_equal(0, get_file_size(SANDBOX_PATH "/to/file.bak"));
	assert_int_equal(4, get_file_size(SANDBOX_PATH "/to/file"));
	assert_int_equal(3, get_file_size(SANDBOX_PATH "/to/new"));

	delete_tree(SANDBOX_PATH "/from");
	delete_tree(SANDBOX_PATH "/to");
}

TEST(hook_is_called_on_file_move)
{
	make_file(SANDBOX_PATH "/src", "src");
	create_empty_file(SANDBOX_PATH "/dst");

	io_args_t args = {
		.arg1.src = SANDBOX_PATH "/src",
		.arg2.dst = SANDBOX_PATH "/dst",
		.arg3.crs = IO_CRS_REPLACE_FILES,

		.overwrite = { .hook = &move_aside_hook },
	};
	ioe_errlst_init(&args.result.errors);

	assert_int_equal(IO_RES_SUCCEEDED, ior_mv(&args));
	assert_int_equal(0, args.result.errors.error_count);
	assert_int_equal(1, hook_called);
	assert_string_equal(SANDBOX_PATH "/dst", hook_path);

	assert_false(file_exists(SANDBOX_PATH "/src"));
	assert_int_equal(0, get_file_size(SANDBOX_PATH "/dst.bak"));
	assert_int_equal(3, get_file_size(SANDBOX_PATH "/dst"));

	delete_file(SANDBOX_PATH "/dst");
	delete_file(SANDBOX_PATH "/dst.bak");
}

TEST(hook_is_not_called_for_directories_on_move)
{
	create_empty_dir(SANDBOX_PATH "/from");
	make_file(SANDBOX_PATH "/from/file", "from");

	create_empty_dir(SANDBOX_PATH "/to");
	create_empty_file(SANDBOX_PATH "/to/file");

	io_args_t args = {
		.arg1.src = SANDBOX_PATH "/from",
		.arg2.dst = SANDBOX_PATH "/to",
		.arg3.crs = IO_CRS_REPLACE_FILES,

		.overwrite = { .hook = &move_aside_hook },
	};
	ioe_errlst_init(&args.result.errors);

	assert_int_equal(IO_RES_SUCCEEDED, ior_mv(&args));
	assert_int_equal(0, args.result.errors.error_count);
	assert_int_equal(1, hook_called);
	assert_string_equal(SANDBOX_PATH "/to/file", hook_path);

	assert_false(file_exists(SANDBOX_PATH "/from"));
	assert_int_equal(0, get_file_size(SANDBOX_PATH "/to/file.bak"));
	assert_int_equal(4, get_file_size(SANDBOX_PATH "/to/file"));

	delete_tree(SANDBOX_PATH "/to");
}

TEST(hook_is_not_called_if_overwrite_is_denied)
{
	create_empty_file(SANDBOX_PATH "/file");

	io_args_t args = {
		.arg1.src = TEST_DATA_PATH "/read/two-lines",
		.arg2.dst = SANDBOX_PATH "/file",
		.arg3.crs = IO_CRS_REPLACE_FILES,

		.confirm = &deny_overwrite,
		.overwrite = { .hook = &move_aside_hook },
	};
	ioe_errlst_init(&args.result.errors);

	assert_int_equal(IO_RES_SUCCEEDED, ior_cp(&args));
	assert_int_equal(0, args.result.errors.error_count);
	assert_int_equal(0, hook_called);

	assert_int_equal(0, get_file_size(SANDBOX_PATH "/file"));

	delete_file(SANDBOX_PATH "/file");
}

TEST(hook_failure_prevents_overwrite_on_copy)
{
	create_empty_file(SANDBOX_PATH "/file");

	io_args_t args = {
		.arg1.src = TEST_DATA_PATH "/read/two-lines",
		.arg2.dst = SANDBOX_PATH "/file",
		.arg3.crs = IO_CRS_REPLACE_FILES,

		.overwrite = { .hook = &failing_hook },
	};
	ioe_errlst_init(&args.result.errors);

	assert_int_equal(IO_RES_FAILED, ior_cp(&args));
	assert_int_equal(1, args.result.errors.error_count);
	ioe_errlst_free(&args.result.errors);
	assert_int_equal(1, hook_called);

	assert_int_equal(0, get_file_size(SANDBOX_PATH "/file"));

	delete_file(SANDBOX_PATH "/file");
}

TEST(hook_failure_prevents_overwrite_on_move)
{
	make_file(SANDBOX_PATH "/src", "src");
	create_empty_file(SANDBOX_PATH "/dst");

	io_args_t args = {
		.arg1.src = SANDBOX_PATH "/src",
		.arg2.dst = SANDBOX_PATH "/dst",
		.arg3.crs = IO_CRS_REPLACE_FILES,

		.overwrite = { .hook = &failing_hook },
	};
	ioe_errlst_init(&args.result.errors);

	assert_int_equal(IO_RES_FAILED, ior_mv(&args));
	assert_int_equal(1, args.result.errors.error_count);
	ioe_errlst_free(&args.result.errors);
	assert_int_equal(1, hook_called);

	assert_int_equal(3, get_file_size(SANDBOX_PATH "/src"));
	assert_int_equal(0, get_file_size(SANDBOX_PATH "/dst"));

	delete_file(SANDBOX_PATH "/src");
	delete_file(SANDBOX_PATH "/dst");
}

/* On Windows, failed rename of a directory over a file is handled by removing
 * the file, which must not bypass the hook. */
TEST(hook_is_called_on_moving_directory_over_file, IF(windows))
{
	create_empty_dir(SANDBOX_PATH "/from");
	make_file(SANDBOX_PATH "/from/file", "from");
	make_file(SANDBOX_PATH "/to", "to");

	io_args_t args = {
		.arg1.src = SANDBOX_PATH "/from",
		.arg2.dst = SANDBOX_PATH "/to",
		.arg3.crs = IO_CRS_REPLACE_FILES,

		.overwrite = { .hook = &failing_hook },
	};
	ioe_errlst_init(&args.result.errors);

	assert_int_equal(IO_RES_FAILED, ior_mv(&args));
	ioe_errlst_free(&args.result.errors);
	assert_int_equal(1, hook_called);

	assert_int_equal(2, get_file_size(SANDBOX_PATH "/to"));
	assert_int_equal(4, get_file_size(SANDBOX_PATH "/from/file"));

	delete_file(SANDBOX_PATH "/to");
	delete_tree(SANDBOX_PATH "/from");
}

/* Moves file to the same path with ".bak" suffix. */
static int
move_aside_hook(void *arg, const char path[],
		const io_cancellation_t *cancellation)
{
	++hook_called;
	strcpy(hook_path, path);

	char bak_path[PATH_MAX + 8];
	snprintf(bak_path, sizeof(bak_path), "%s.bak", path);
	return rename(path, bak_path);
}

static int
failing_hook(void *arg, const char path[],
		const io_cancellation_t *cancellation)
{
	++hook_called;
	return 1;
}

static int
deny_overwrite(io_args_t *args, const char src[], const char dst[])
{
	return 0;
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 filetype=c : */
