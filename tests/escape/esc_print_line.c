#include <stic.h>

#include <stddef.h> /* NULL */

#include <test-utils.h>

#include "../../src/ui/colors.h"
#include "../../src/ui/escape.h"

static int measure(const char line[]);

SETUP_ONCE()
{
	try_enable_utf8_locale();
}

TEST(escape_sequences_do_not_affect_position, IF(utf8_locale))
{
	/* A double-width character, two backspaces and two more characters. */
	assert_int_equal(4, measure("ab\u6f22\b\bcd"));
	assert_int_equal(4, measure("ab\u6f22\b\033[1m\bcd"));
	assert_int_equal(4, measure("ab\u6f22\033[1m\b\033[1m\b\033[1mcd"));
}

TEST(double_width_character_is_replaced_as_a_whole, IF(utf8_locale))
{
	assert_int_equal(3, measure("ab\u6f22\bc"));
	assert_int_equal(3, measure("ab\u6f22\b\033[1mc"));
}

/* Retrieves position of the cursor after drawing the line. */
static int
measure(const char line[])
{
	const col_attr_t def_color = { .fg = -1, .bg = -1 };
	esc_state state;
	esc_state_init(&state, &def_color, 16);

	int printed;
	(void)esc_print_line(line, /*win=*/NULL, 0, 0, 20, /*dry_run=*/1,
			/*truncated=*/0, &state, &printed);
	return printed;
}

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 filetype=c : */
