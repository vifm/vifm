#include <stic.h>

#include <test-utils.h>

#include "../../src/filetype.h"
#include "../../src/running.h"
#include "../../src/status.h"

TEST(system_shell_exists)
{
#ifdef _WIN32
	const char *const shell = "cmd";
#else
	const char *const shell = "sh";
#endif
	assert_int_equal(EI_PATH_YES, rn_cmd_exists(shell));
}

TEST(start_always_exists_in_cmd_like_shells)
{
	curr_stats.shell_type = ST_CMD;
	assert_int_equal(EI_SHELL_YES, rn_cmd_exists("start"));

	curr_stats.shell_type = ST_YORI;
	assert_int_equal(EI_SHELL_YES, rn_cmd_exists("start"));
}

TEST(exe_path_with_backslashes, IF(windows))
{
	ft_init(&rn_cmd_exists);
	create_dir(SANDBOX_PATH "/dir");
	create_executable(SANDBOX_PATH "/dir/exe.exe");

	assert_int_equal(EI_PATH_YES,
			ft_exists("\"" SANDBOX_PATH "\\dir\\exe.exe" "\""));

	remove_file(SANDBOX_PATH "/dir/exe.exe");
	remove_dir(SANDBOX_PATH "/dir");
	ft_init(NULL);
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 filetype=c : */
