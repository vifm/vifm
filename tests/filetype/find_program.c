#include <stic.h>

#include <stdlib.h>
#include <string.h>

#include <test-utils.h>

#include "../../src/filetype.h"
#include "../../src/utils/str.h"

static ExistsIn prog_exists(const char name[]);

TEST(find_program)
{
	const char *prog_cmd;

	ft_init(&prog_exists);

	assoc_programs("*.tar.bz2", "no console prog", 0, 0);
	assoc_programs("*.tar.bz2", "console prog", 0, 0);

	assert_true((prog_cmd = ft_get_program("file.version.tar.bz2")) != NULL);
	assert_string_equal("console prog", prog_cmd);
}

static ExistsIn
prog_exists(const char name[])
{
	return (stroscmp(name, "console") == 0 ? EI_PATH_YES : EI_PATH_NO);
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 filetype=c : */
