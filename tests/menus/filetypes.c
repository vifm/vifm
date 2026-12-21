#include <stic.h>

#include <stddef.h> /* NULL */
#include <stdio.h> /* snprintf() */
#include <string.h> /* strcpy() strstr() */

#include <test-utils.h>

#include "../../src/cfg/config.h"
#include "../../src/compat/fs_limits.h"
#include "../../src/engine/keys.h"
#include "../../src/engine/mode.h"
#include "../../src/int/file_magic.h"
#include "../../src/modes/cmdline.h"
#include "../../src/modes/menu.h"
#include "../../src/modes/modes.h"
#include "../../src/modes/wk.h"
#include "../../src/ui/ui.h"
#include "../../src/utils/env.h"
#include "../../src/utils/fs.h"
#include "../../src/utils/str.h"
#include "../../src/cmd_core.h"
#include "../../src/filelist.h"
#include "../../src/filetype.h"
#include "../../src/status.h"

static ExistsIn fake_prog_exists(const char name[]);
static void setup_file_test(void);
static void check_desktop_items(void);
static int can_test_desktop_files(void);

static line_stats_t *stats;
static char cwd[PATH_MAX + 1];

SETUP_ONCE()
{
	stats = get_line_stats();

	assert_non_null(get_cwd(cwd, sizeof(cwd)));

	ft_init(&fake_prog_exists);
	conf_setup();
}

TEARDOWN_ONCE()
{
	conf_teardown();
}

SETUP()
{
	modes_init();
	cmds_init();

	curr_view = &lwin;
	other_view = &rwin;
	view_setup(&lwin);

	make_abs_path(lwin.curr_dir, sizeof(lwin.curr_dir), TEST_DATA_PATH, "", cwd);
	populate_dir_list(&lwin, 0);

	curr_stats.load_stage = -1;

	ft_reset(0);
}

TEARDOWN()
{
	vle_keys_reset();

	view_teardown(&lwin);
	curr_view = NULL;
	other_view = NULL;

	curr_stats.load_stage = 0;
}

TEST(opening_a_directory_works)
{
	assert_success(cmds_dispatch("file", &lwin, CIT_COMMAND));

	(void)vle_keys_exec(WK_CR);

	char new_path[PATH_MAX + 1];
	make_abs_path(new_path, sizeof(new_path), TEST_DATA_PATH, "color-schemes",
			cwd);
	assert_true(paths_are_same(lwin.curr_dir, new_path));

	(void)vle_keys_exec(WK_ESC);
}

TEST(no_menu_for_fake_entry)
{
	get_current_entry(&lwin)->name[0] = '\0';
	assert_success(cmds_dispatch("file", &lwin, CIT_COMMAND));
	assert_true(vle_mode_is(NORMAL_MODE));
}

TEST(c_key_is_handled)
{
	assert_success(cmds_dispatch("file", &lwin, CIT_COMMAND));

	(void)vle_keys_exec(WK_c);
	assert_true(vle_mode_is(CMDLINE_MODE));

	assert_wstring_equal(L"!vifm", stats->line);

	(void)vle_keys_exec_timed_out(WK_ESC);
}

TEST(unknown_key_is_ignored)
{
	assert_success(cmds_dispatch("file", &lwin, CIT_COMMAND));

	(void)vle_keys_exec(WK_t);
	(void)vle_keys_exec(WK_CR);

	char new_path[PATH_MAX + 1];
	make_abs_path(new_path, sizeof(new_path), TEST_DATA_PATH, "color-schemes",
			cwd);
	assert_true(paths_are_same(lwin.curr_dir, new_path));

	(void)vle_keys_exec(WK_ESC);
}

TEST(file_can_show_missing_entries)
{
	setup_file_test();

	assert_success(cmds_dispatch1("file", &lwin, CIT_COMMAND));

	assert_int_equal(3, menu_get_current()->len);
	assert_string_equal("vifm:-     no-cat", menu_get_current()->items[0]);
	assert_string_equal("vifm:path  cat", menu_get_current()->items[1]);
	assert_string_equal("vifm:-     no-echo", menu_get_current()->items[2]);

	(void)vle_keys_exec(WK_ESC);
}

TEST(file_can_hide_missing_entries)
{
	cfg.hide_missing_progs = 1;

	setup_file_test();

	assert_success(cmds_dispatch1("file", &lwin, CIT_COMMAND));

	assert_int_equal(1, menu_get_current()->len);
	assert_string_equal("vifm:path  cat", menu_get_current()->items[0]);

	(void)vle_keys_exec(WK_ESC);

	cfg.hide_missing_progs = 0;
}

TEST(desktop_handlers, IF(can_test_desktop_files))
{
	create_dir(SANDBOX_PATH "/applications");
	create_dir(SANDBOX_PATH "/files");
	make_file(SANDBOX_PATH "/files/file.txt", "some text\n");

	/* Use the mime-type reported by the available detection method. */
	const char *mime = get_mimetype(SANDBOX_PATH "/files/file.txt", 0);
	/* Can't test desktop files without knowing mime type and
	 * have_mime_type_detection() checks for detection working, but verify here
	 * too. */
	assert_non_null(mime);

	char desktop[256];
	snprintf(desktop, sizeof(desktop),
			"[Desktop Entry]\nName=DesktopProg\nExec=desktop-prog %%f\n"
			"MimeType=%s;\n", mime);
	make_file(SANDBOX_PATH "/applications/vifm-test.desktop", desktop);

	char xdg_home[PATH_MAX + 1];
	make_abs_path(xdg_home, sizeof(xdg_home), SANDBOX_PATH, "", cwd);
	env_set("XDG_DATA_HOME", xdg_home);

	make_abs_path(lwin.curr_dir, sizeof(lwin.curr_dir), SANDBOX_PATH, "files",
			cwd);
	populate_dir_list(&lwin, 0);

	/* Only desktop handlers. */
	cfg.desktop_files = 1;
	assert_success(cmds_dispatch1("file", &lwin, CIT_COMMAND));
	check_desktop_items();
	(void)vle_keys_exec(WK_ESC);

	/* Both kinds of handlers. */
	assert_success(cmds_dispatch1("filetype file.txt cat", &lwin,
				CIT_COMMAND));
	assert_success(cmds_dispatch1("file", &lwin, CIT_COMMAND));
	assert_true(menu_get_current()->len >= 2);
	assert_true(ends_with(menu_get_current()->items[0], " cat"));
	check_desktop_items();
	(void)vle_keys_exec(WK_ESC);

	/* Disabling desktop files leaves only the configured handler. */
	cfg.desktop_files = 0;
	assert_success(cmds_dispatch1("file", &lwin, CIT_COMMAND));
	assert_int_equal(1, menu_get_current()->len);
	assert_string_equal("vifm:path  cat", menu_get_current()->items[0]);
	(void)vle_keys_exec(WK_ESC);

	env_remove("XDG_DATA_HOME");
	remove_file(SANDBOX_PATH "/applications/vifm-test.desktop");

	remove_file(SANDBOX_PATH "/files/file.txt");
	remove_dir(SANDBOX_PATH "/files");
	remove_dir(SANDBOX_PATH "/applications");
}

TEST(pseudo_entry_is_always_present_for_directories)
{
	assoc_programs("{bla-*/}", "abc-run %c", 0, 0);

	assert_success(cmds_dispatch("filetype bla-dir/", &lwin, CIT_COMMAND));

	assert_int_equal(2, menu_get_current()->len);
	assert_string_equal("vifm:path  {Enter directory} " VIFM_PSEUDO_CMD,
			menu_get_current()->items[0]);
	assert_string_equal("vifm:path                    abc-run %c",
			menu_get_current()->items[1]);

	(void)vle_keys_exec(WK_ESC);
}

TEST(no_menu_if_no_handlers)
{
	assert_failure(cmds_dispatch("filetype bla-file", &lwin, CIT_COMMAND));
}

TEST(filetypes_menu)
{
	assoc_programs("{a,b,c}", "abc-run %c", 0, 0);

	assert_success(cmds_dispatch("filetype b", &lwin, CIT_COMMAND));

	assert_int_equal(1, menu_get_current()->len);
	assert_string_equal("vifm:path  abc-run %c", menu_get_current()->items[0]);

	(void)vle_keys_exec(WK_ESC);
}

TEST(fileviewers_menu)
{
	assoc_viewers("{a,b,c}", "abc-view %c");

	assert_success(cmds_dispatch("fileviewer c", &lwin, CIT_COMMAND));

	assert_int_equal(1, menu_get_current()->len);
	assert_string_equal("vifm:path  abc-view %c", menu_get_current()->items[0]);

	(void)vle_keys_exec(WK_ESC);
}

static ExistsIn
fake_prog_exists(const char name[])
{
	return (!starts_with_lit(name, "no-") ? EI_PATH_YES : EI_PATH_NO);
}

static void
setup_file_test(void)
{
	dir_entry_t *entry = get_current_entry(&lwin);

	update_string(&entry->name, "test-file");
	entry->type = FT_REG;

	assert_success(cmds_dispatch("filetype test-file no-cat", &lwin,
				CIT_COMMAND));
	assert_success(cmds_dispatch("filetype test-file cat", &lwin, CIT_COMMAND));
	assert_success(cmds_dispatch("filetype test-file no-echo", &lwin,
				CIT_COMMAND));
}

/* Checks that menu items aren't separators and that the test desktop entry is
 * among them. */
static void
check_desktop_items(void)
{
	const menu_data_t *m = menu_get_current();
	int found = 0;
	int i;
	for(i = 0; i < m->len; ++i)
	{
		assert_false(m->items[i][0] == '\0');
		found |= (strstr(m->items[i], "desktop-prog") != NULL);
	}
	assert_true(found);
}

static int
can_test_desktop_files(void)
{
	return not_windows() && have_mime_type_detection();
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 : */
