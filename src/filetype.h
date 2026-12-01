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

#ifndef VIFM__FILETYPE_H__
#define VIFM__FILETYPE_H__

#define VIFM_PSEUDO_CMD "vifm"

struct matchers_t;

/* Type of file association by its source. */
typedef enum
{
	ART_BUILTIN, /* Builtin type of association, set automatically by vifm. */
	ART_CUSTOM,  /* Custom type of association, which is set by user. */
}
AssocRecordType;

/* Type of viewers. */
typedef enum
{
	VK_TEXTUAL,      /* Regular text preview. */
	VK_GRAPHICAL,    /* Graphics by external means. */
	VK_PASS_THROUGH, /* Graphics by directly influencing terminal state. */
}
ViewerKind;

/* Defined separately to not confuse compiler with switch cases. */
enum
{
	EI_PRESENT_FLAG = 0x8000 /* The command/handler is present and can be used. */
};
/* A combination of a kind of a command/handler and whether it's present.  Only
 * the EI_PRESENT_FLAG is a meaningful bit field, the rest are merely organized
 * to not clash. */
typedef enum
{
	/* An executable somewhere in $PATH. */
	EI_PATH_NO     = 0x0020,                   /* Not found in $PATH. */
	EI_PATH_YES    = 0x0020 | EI_PRESENT_FLAG, /* Found in $PATH. */
	EI_PATH_SHOULD = 0x0021 | EI_PRESENT_FLAG, /* Assumed to exist in $PATH or,
	                                              possibly, a shell builtin. */

	/* A builtin of a shell, which may not have an executable counterpart. */
	EI_SHELL_YES = 0x0040 | EI_PRESENT_FLAG, /* Recognized as a shell builtin. */

	/* A handler provided by a plugin. */
	EI_LUA_NO  = 0x0080,                   /* A non-existent Lua handler. */
	EI_LUA_YES = 0x0080 | EI_PRESENT_FLAG, /* An existing Lua handler. */
}
ExistsIn;

typedef struct
{
	char *command;
	char *description;
	AssocRecordType type;
}
assoc_record_t;

/* It's guarantied that for existent association there is at least one element
 * in the records list */
typedef struct
{
	assoc_record_t *list;
	int count;
}
assoc_records_t;

/* List of matchers which matches if any matcher does. */
typedef struct
{
	struct matchers_t **list; /* Disjunction of matching mechanisms. */
	int count;                /* Size of the list. */
}
matchers_group_t;

/* Single file association entry. */
typedef struct
{
	matchers_group_t mg;     /* Matching mechanism. */
	assoc_records_t records; /* Associated programs. */
}
assoc_t;

typedef struct
{
	assoc_t *list;
	int count;
}
assoc_list_t;

/* Prototype for an external function that checks existence of a command by its
 * name.  Should return a value classifying the command and indicating its
 * availability. */
typedef ExistsIn (*external_command_exists_t)(const char name[]);

/* Predefined fake builtin command. */
extern const assoc_record_t NONE_PSEUDO_PROG;

/* All registered non-X filetypes. */
extern assoc_list_t filetypes;
/* All registered X filetypes. */
extern assoc_list_t xfiletypes;
/* All registered viewers. */
extern assoc_list_t fileviewers;

/* Unit setup. */

/* Configures external functions for filetype unit.  If ece_func is NULL or this
 * function is not called, the module acts like all commands exist. */
void ft_init(external_command_exists_t ece_func);

/* Checks whether the command exists from the point of view of this unit.
 * Returns a value classifying the command and indicating its availability. */
ExistsIn ft_exists(const char cmd[]);

/* Resets associations set by :filetype, :filextype and :fileviewer commands.
 * Also registers default file associations. */
void ft_reset(int in_x);

/* Programs. */

/* Gets default program that can be used to handle the file.  Returns command
 * on success, otherwise NULL is returned. */
const char * ft_get_program(const char file[]);

/* Gets list of programs associated with specified file name.  Returns the list.
 * Caller should free the result by calling ft_assoc_records_free() on it. */
assoc_records_t ft_get_all_programs(const char file[]);

/* Associates a group of matchers with each item in the list of comma separated
 * programs either for X or non-X associations and depending on current
 * execution environment.  Takes over ownership of the matchers group. */
void ft_set_programs(matchers_group_t mg, const char programs[], int for_x,
		int in_x);

/* Viewers. */

/* Gets viewer for file.  Returns NULL if no suitable viewer available,
 * otherwise returns pointer to string stored internally. */
const char * ft_get_viewer(const char file[]);

struct strlist_t;

/* Gets all existing viewers for file.  Returns the list, which can be empty. */
struct strlist_t ft_get_viewers(const char file[]);

/* Moves the specified viewer to the top by rotating the subset of viewers that
 * match the specified files. */
void ft_move_viewer_to_top(const char file[], const char viewer[]);

/* Moves the bottom viewer to the top, top to the second place, etc. */
void ft_move_viewer_cycle_prev(const char file[]);

/* Moves the current top viewer to the bottom, second place to the top, etc. */
void ft_move_viewer_cycle_next(const char file[]);

/* Gets list of programs associated with specified file name.  Returns the list.
 * Caller should free the result by calling ft_assoc_records_free() on it. */
assoc_records_t ft_get_all_viewers(const char file[]);

/* Associates a group of matchers with each item in the list of comma separated
 * viewers.  Takes ownership over the matchers group. */
void ft_set_viewers(matchers_group_t mg, const char viewers[]);

/* Guesses kind of viewer from the invocation command.  The parameter can be
 * empty or NULL in which case textual kind is implied.  Returns the kind. */
ViewerKind ft_viewer_kind(const char viewer[]);

/* Records managing. */

/* Checks that given pair of pattern and command exists in specified list of
 * associations.  Returns non-zero if so, otherwise zero is returned. */
int ft_assoc_exists(const assoc_list_t *assocs, const char pattern[],
		const char cmd[]);

void ft_assoc_record_add(assoc_records_t *assocs, const char *command,
		const char *description);

void ft_assoc_record_add_all(assoc_records_t *assocs,
		const assoc_records_t *src);

/* After this call the structure contains NULL values. */
void ft_assoc_records_free(assoc_records_t *records);

/* Matchers group. */

/* Parses comma-separated list of matchers.  Returns zero on success and sets
 * *error to NULL, otherwise *error is set to an error message. */
int ft_mg_from_string(const char str[], matchers_group_t *mg, char **error);

/* Turns group of matchers into a comma-separated list.  Returns NULL on
 * errors. */
char * ft_mg_to_string(const matchers_group_t *mg);

#endif /* VIFM__FILETYPE_H__ */

/* vim: set tabstop=2 softtabstop=2 shiftwidth=2 noexpandtab cinoptions-=(0 : */
/* vim: set cinoptions+=t0 filetype=c : */
