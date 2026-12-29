#include <stic.h>

#include <test-utils.h>

#include "../../src/utils/str.h"

SETUP_ONCE()
{
	try_enable_utf8_locale();
}

TEST(valid_wchar_is_returned, IF(utf8_locale))
{
	assert_int_equal(L'a', get_first_wchar("ab"));
}

#ifndef _WIN32

TEST(broken_char_is_chopped, IF(utf8_locale))
{
	assert_int_equal(L'\361', get_first_wchar("\361b"));
}

TEST(broken_second_char_does_not_matter, IF(utf8_locale))
{
	assert_int_equal(0x6f22, get_first_wchar("\xe6\xbc\xa2\361"));
	assert_int_equal(L'a', get_first_wchar("a\361"));
}

#endif

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 : */
