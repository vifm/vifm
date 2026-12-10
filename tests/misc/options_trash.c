#include <stic.h>

#include <test-utils.h>

#include "../../src/cfg/config.h"
#include "../../src/engine/cmds.h"
#include "../../src/ui/column_view.h"
#include "../../src/ui/ui.h"
#include "../../src/cmd_core.h"

SETUP()
{
	cmds_init();

	view_setup(&lwin);
	lwin.columns = columns_create();
	curr_view = &lwin;

	view_setup(&rwin);
	rwin.columns = columns_create();
	other_view = &rwin;

	opt_handlers_setup();
}

TEARDOWN()
{
	opt_handlers_teardown();

	vle_cmds_reset();

	view_teardown(&lwin);
	view_teardown(&rwin);

	columns_teardown();
}

TEST(trashonoverwrite)
{
	assert_false(cfg.trash_on_overwrite);

	assert_success(cmds_dispatch("set trashonoverwrite", &lwin, CIT_COMMAND));
	assert_true(cfg.trash_on_overwrite);

	assert_success(cmds_dispatch("set notrashonoverwrite", &lwin, CIT_COMMAND));
	assert_false(cfg.trash_on_overwrite);
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 filetype=c : */
