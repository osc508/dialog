/*
 *  a11y.c -- describe widgets to screen readers
 *
 *  Copyright 2026	Henry Catalini Smith
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU Lesser General Public License, version 2.1
 *  as published by the Free Software Foundation.
 *
 *  This program is distributed in the hope that it will be useful, but
 *  WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this program; if not, write to
 *	Free Software Foundation, Inc.
 *	51 Franklin St., Fifth Floor
 *	Boston, MA 02110, USA.
 */

#include <dlg_internals.h>
#include <dlg_keys.h>
#include <dlg_a11y.h>

#include <wchar.h>

/*
 * The terminal's messages are mixed with what the user types.  ncurses can
 * tell them apart, if the way in which they begin is defined as a key.
 */
#if defined(NCURSES_VERSION) && defined(NCURSES_EXT_FUNCS)
#define USE_OSC508 1
#else
#define USE_OSC508 0
#endif

/* far from the codes which ncurses assigns to extended keys */
#define KEY_CSI_MESSAGE	(KEY_MAX + 0x1000)
#define KEY_OSC_MESSAGE	(KEY_MAX + 0x1001)

#define CSI_MESSAGE	"\033[?"
#define OSC_MESSAGE	"\033]508;"

#define MESSAGE_TIMEOUT 1000	/* msecs to wait for the rest of a message */
#define SUPPORT_TIMEOUT 500	/* msecs to wait for an answer */
#define DEMAND_TIMEOUT	100	/* msecs to wait for a screen reader */

#define NO_CODE		(-1)

#define MAX_LABEL	1000	/* bytes, to fit into one announcement */

typedef struct {
    DLG_A11Y *node;
    const char *key;
    int click;			/* what dlg_mouse_wgetch() returns for these */
    int up;
    int down;
} PART;

struct _dlg_a11y_tree {
    struct osc508_tree *tree;
    WINDOW *win;
    int widget;			/* tells it from others, see dlg_a11y_key() */
    PART *parts;
    int used;
    int size;
};

static struct osc508_client *client;
static DLG_A11Y_TREE *shown;	/* describes the current widget */
static DLG_A11Y_TREE *making;	/* between dlg_a11y_begin and dlg_a11y_end */
static bool unsent;
static int action = NO_CODE;
static char *news;		/* text to announce along with the tree */

/* what dlg_a11y_focus() saw the last time */
static char *last_item;
static int last_button;
static bool on_button;

/******************************************************************************
 * Trees
 ******************************************************************************/

static void
free_tree(DLG_A11Y_TREE * tree)
{
    if (tree != NULL) {
	osc508_tree_free(tree->tree);
	free(tree->parts);
	free(tree);
    }
}

static PART *
find_part(DLG_A11Y_TREE * tree, const DLG_A11Y * node, const char *key)
{
    int n;

    if (tree != NULL) {
	/* parts are mostly looked for just after they are added */
	for (n = tree->used - 1; n >= 0; --n) {
	    PART *part = tree->parts + n;
	    if (part->node == node
		|| (key != NULL && !strcmp(part->key, key)))
		return part;
	}
    }
    return NULL;
}

static const char *
key_of(const DLG_A11Y * node)
{
    const PART *part = (node != NULL) ? find_part(making, node, NULL) : NULL;
    return (part != NULL) ? part->key : NULL;
}

static void
forget_focus(void)
{
    free(last_item);
    last_item = NULL;
    last_button = 0;
    on_button = FALSE;
}

/*
 * Convert a string to UTF-8, without control characters or dialog's own color
 * escapes.
 */
static char *
to_utf8(const char *string, bool escapes, bool lines)
{
    size_t have = (string != NULL) ? strlen(string) : 0;
    char *result = dlg_malloc(char, (3 * have) + 5);
    char *d = result;
    mbstate_t state;

    assert_ptr(result, "to_utf8");
    memset(&state, 0, sizeof(state));
    while (have != 0) {
	wchar_t wide = 0;
	unsigned long ch;
	size_t len;

	if (escapes && have > 2 && string[0] == '\\' && string[1] == 'Z') {
	    string += 3;
	    have -= 3;
	    continue;
	}
	len = mbrtowc(&wide, string, have, &state);
	if (len == 0 || len > have) {
	    memset(&state, 0, sizeof(state));
	    len = 1;
	    ch = 0xfffd;
	} else {
	    ch = (unsigned long) wide;
	}
	string += len;
	have -= len;

	if (ch == '\n' && lines) {
	    ;
	} else if (ch == '\n' || ch == TAB) {
	    ch = ' ';
	} else if (ch < 32 || (ch >= 127 && ch < 160)) {
	    continue;
	} else if ((ch >= 0xd800 && ch < 0xe000) || ch > 0x10ffff) {
	    ch = 0xfffd;
	}

	if (ch < 0x80) {
	    *d++ = (char) ch;
	} else if (ch < 0x800) {
	    *d++ = (char) (0xc0 | (ch >> 6));
	    *d++ = (char) (0x80 | (ch & 0x3f));
	} else if (ch < 0x10000) {
	    *d++ = (char) (0xe0 | (ch >> 12));
	    *d++ = (char) (0x80 | ((ch >> 6) & 0x3f));
	    *d++ = (char) (0x80 | (ch & 0x3f));
	} else {
	    *d++ = (char) (0xf0 | (ch >> 18));
	    *d++ = (char) (0x80 | ((ch >> 12) & 0x3f));
	    *d++ = (char) (0x80 | ((ch >> 6) & 0x3f));
	    *d++ = (char) (0x80 | (ch & 0x3f));
	}
    }
    *d = '\0';
    return result;
}

/* Trim blanks from both ends, and reduce those between words to one. */
static void
trim_blanks(char *string)
{
    char *d = string;
    const char *s;

    for (s = string; *s != '\0'; ++s) {
	if (*s != ' ' || (d != string && d[-1] != ' '))
	    *d++ = *s;
    }
    if (d != string && d[-1] == ' ')
	--d;
    *d = '\0';
}

/*
 * Copy a string to the tree which is being made, on one line.  The result is
 * null if there is nothing in it, as for a label or a description.
 */
const char *
dlg_a11y_text(const char *string)
{
    char *copy = to_utf8(string, dialog_vars.colors, FALSE);
    const char *result = NULL;

    trim_blanks(copy);
    if (*copy != '\0')
	result = osc508_text(making->tree, "%s", copy);
    free(copy);
    return result;
}

/*
 * The key of a part of the widget which is being described.  Each widget has
 * keys of its own.  Otherwise a button would seem to be the one of the previous
 * widget with a new label, and nobody would hear that there is a new widget.
 */
const char *
dlg_a11y_key(const char *name)
{
    return ((making->widget == 0)
	    ? osc508_text(making->tree, "%s", name)
	    : osc508_text(making->tree, "%d.%s", making->widget, name));
}

DLG_A11Y *
dlg_a11y_add(DLG_A11Y * parent, enum osc508_role role, const char *name, int index)
{
    const char *key = dlg_a11y_key((index < 0)
				   ? name
				   : osc508_text(making->tree, "%s:%d", name, index));
    PART *part;

    if (making->used >= making->size) {
	making->size = 2 * making->size + 32;
	making->parts = dlg_realloc(PART, (size_t) making->size, making->parts);
	assert_ptr(making->parts, "dlg_a11y_add");
    }
    part = making->parts + making->used++;
    part->node = osc508_add(making->tree, parent, role, key);
    part->key = key;
    part->click = NO_CODE;
    part->up = NO_CODE;
    part->down = NO_CODE;
    return part->node;
}

static DLG_A11Y *
add_text(DLG_A11Y * parent, const char *name, int index, const char *string)
{
    const char *label = dlg_a11y_text(string);
    DLG_A11Y *result = NULL;

    if (label != NULL) {
	result = dlg_a11y_add(parent, OSC508_ROLE_TEXT, name, index);
	result->label = label;
    }
    return result;
}

/*
 * Start describing a widget.  A terminal says the name of a dialog when it
 * opens, which is its title and prompt.  For an alert, whose prompt is the
 * whole point, it is the title, followed by the prompt as a description.
 */
DLG_A11Y *
dlg_a11y_begin(WINDOW *win, enum osc508_role role, const char *title, const char *prompt)
{
    static int widgets = 0;
    DLG_A11Y *root;
    DLG_A11Y *result;
    int names = 0;

    if (client == NULL || osc508_supported(client) == 0)
	return NULL;

    making = dlg_calloc(DLG_A11Y_TREE, 1);
    assert_ptr(making, "dlg_a11y_begin");
    making->win = win;
    making->tree = osc508_tree_new();
    assert_ptr(making->tree, "dlg_a11y_begin");

    root = dlg_a11y_add(NULL, OSC508_ROLE_GENERIC, "screen", -1);
    (void) add_text(root, "backtitle", -1, dialog_vars.backtitle);

    /* all widgets share what is above */
    making->widget = ((shown != NULL && shown->win == win)
		      ? shown->widget
		      : ++widgets);
    result = dlg_a11y_add(root, role, "dialog", -1);
    dlg_a11y_bounds(result, win, 0, 0, getmaxy(win), getmaxx(win));
    if (add_text(result, "title", -1, title) != NULL)
	result->labelled_by[names++] = dlg_a11y_key("title");

    if (role == OSC508_ROLE_ALERTDIALOG) {
	result->description = dlg_a11y_text(prompt);
	if (prompt != NULL) {
	    char *copy = dlg_strclone(prompt);
	    char *line = copy;
	    int row = 0;

	    while (line != NULL) {
		char *next = strchr(line, '\n');
		if (next != NULL)
		    *next++ = '\0';
		(void) add_text(result, "prompt", row++, line);
		line = next;
	    }
	    free(copy);
	}
    } else if (add_text(result, "prompt", -1, prompt) != NULL) {
	result->labelled_by[names++] = dlg_a11y_key("prompt");
    }
    if (names == 0)
	result->label = dlg_a11y_text(dialog_vars.backtitle);
    (void) add_text(result, "hline", -1, dialog_vars.help_line);
    return result;
}

/*
 * The widget is described.  The tree is sent when the screen is up to date.
 */
void
dlg_a11y_end(DLG_A11Y * focus)
{
    making->tree->focus = key_of(focus);
    free_tree(shown);
    shown = making;
    making = NULL;
    unsent = TRUE;
}

/******************************************************************************
 * Parts of widgets
 ******************************************************************************/

/*
 * Tell where a part is.  Terminals highlight it when it is being read.
 */
void
dlg_a11y_bounds(DLG_A11Y * node, WINDOW *win, int y, int x, int height, int width)
{
    height = MIN(height, getmaxy(win) - y);
    width = MIN(width, getmaxx(win) - x);
    if (y >= 0 && x >= 0 && height > 0 && width > 0) {
	osc508_set_bounds(node, getbegx(win) + x, getbegy(win) + y, width, height);
    }
}

/*
 * Let screen readers click on a part.
 */
void
dlg_a11y_click(DLG_A11Y * node, int code)
{
    find_part(making, node, NULL)->click = code;
    node->actions |= OSC508_ACTION_CLICK;
}

/*
 * Let screen readers change the value of a part.
 */
void
dlg_a11y_steps(DLG_A11Y * node, int up, int down)
{
    PART *part = find_part(making, node, NULL);

    part->up = up;
    part->down = down;
    node->actions |= OSC508_ACTION_INCREMENT | OSC508_ACTION_DECREMENT;
}

/*
 * Describe a row of buttons.  The result is the one which is highlighted.
 */
DLG_A11Y *
dlg_a11y_buttons(DLG_A11Y * parent, const char **labels, int selected)
{
    DLG_A11Y *result = NULL;
    int n;

    for (n = 0; labels != NULL && labels[n] != NULL; ++n) {
	DLG_A11Y *node = dlg_a11y_add(parent, OSC508_ROLE_BUTTON, "button", n);
	int y, x, width;

	node->label = dlg_a11y_text(labels[n]);
	if (dlg_mouse_find_button(n, &y, &x, &width)) {
	    dlg_a11y_bounds(node, stdscr, y, x, 1, width);
	    dlg_a11y_click(node, DLGK_MOUSE(n));
	}
	if (n == selected)
	    result = node;
    }
    return result;
}

/*
 * Describe an item of a list, with the parts of it that are shown.
 */
DLG_A11Y *
dlg_a11y_item(DLG_A11Y * list, enum osc508_role role, const DIALOG_LISTITEM * item, int index)
{
    DLG_A11Y *result = dlg_a11y_add(list, role, "item", index);
    const char *name = dialog_vars.no_tags ? NULL : dlg_a11y_text(item->name);
    const char *text = dialog_vars.no_items ? NULL : dlg_a11y_text(item->text);

    if (dialog_vars.no_items && name == NULL)
	name = dlg_a11y_text(item->name);
    if (name != NULL && text != NULL) {
	result->label = osc508_text(making->tree, "%s, %s", name, text);
    } else {
	result->label = (name != NULL) ? name : text;
    }
    if (dialog_vars.item_help)
	result->description = dlg_a11y_text(item->help);
    return result;
}

static void
add_news(const char *string)
{
    size_t have = (news != NULL) ? strlen(news) : 0;
    char *result = dlg_realloc(char, have + strlen(string) + 2, news);

    assert_ptr(result, "add_news");
    sprintf(result + have, "%s%s", have ? " " : "", string);
    news = result;
}

/*
 * Describe the text shown in a window, line by line.  Lines keep their names
 * when they are scrolled.  If asked, announce those which were not there in the
 * previous description of the widget.
 */
void
dlg_a11y_lines(DLG_A11Y * parent, WINDOW *win, int rows, bool changes)
{
    int cols = getmaxx(win);
    int save_y, save_x;
    int row;

    getyx(win, save_y, save_x);
    for (row = 0; row < rows; ++row) {
	const char *label;
#ifdef USE_WIDE_CURSES
	wchar_t *wide = dlg_calloc(wchar_t, cols + 1);
	size_t size = (size_t) (cols + 1) * MB_CUR_MAX;
	char *line = dlg_calloc(char, size + 1);

	assert_ptr(wide, "dlg_a11y_lines");
	assert_ptr(line, "dlg_a11y_lines");
	if (mvwinnwstr(win, row, 0, wide, cols) == ERR
	    || wcstombs(line, wide, size) == (size_t) -1)
	    *line = '\0';
	free(wide);
#else
	char *line = dlg_calloc(char, cols + 1);

	assert_ptr(line, "dlg_a11y_lines");
	if (mvwinnstr(win, row, 0, line, cols) == ERR)
	    *line = '\0';
#endif
	if ((label = dlg_a11y_text(line)) != NULL) {
	    DLG_A11Y *node;
	    unsigned long hash = 5381;
	    const char *s;
	    char name[40];
	    int copy = 0;

	    for (s = label; *s != '\0'; ++s)
		hash = ((hash * 33) ^ UCH(*s)) & 0xffffffffUL;
	    do {
		sprintf(name, "line:%lx:%d", hash, copy++);
	    } while (find_part(making, NULL, dlg_a11y_key(name)) != NULL);

	    node = dlg_a11y_add(parent, OSC508_ROLE_TEXT, name, -1);
	    node->label = label;
	    dlg_a11y_bounds(node, win, row, 0, 1, cols);
	    if (changes && shown != NULL && shown->win == making->win
		&& find_part(shown, NULL, dlg_a11y_key(name)) == NULL)
		add_news(label);
	}
	free(line);
    }
    (void) wmove(win, save_y, save_x);
}

static int
count_utf8(const char *string)
{
    int result = 0;

    for (; *string != '\0'; ++string) {
	if ((UCH(*string) & 0xc0) != 0x80)
	    ++result;
    }
    return result;
}

/*
 * Describe the text which the user is editing, and where the cursor is in it.
 * Like dlg_edit_string(), that counts bytes.  Screen readers count characters.
 */
void
dlg_a11y_edit(DLG_A11Y * node, const char *string, int chr_offset, bool hidden)
{
    if (hidden) {
	node->secret = 1;
    } else {
	char *copy = to_utf8(string, FALSE, node->multiline);

	node->value = osc508_text(making->tree, "%s", copy);
	free(copy);
	if (chr_offset >= 0) {
	    char *before = dlg_strclone(string);
	    int caret;

	    if (chr_offset < (int) strlen(before))
		before[chr_offset] = '\0';
	    copy = to_utf8(before, FALSE, node->multiline);
	    caret = count_utf8(copy);
	    osc508_set_selection(node, caret, caret);
	    free(copy);
	    free(before);
	}
    }
}

/*
 * In some widgets, one item and one button are highlighted at the same time:
 * the up/down arrows change the item, and the tab key changes the button.  A
 * screen reader can only follow one of them, so use the last to have changed.
 */
DLG_A11Y *
dlg_a11y_focus(DLG_A11Y * item, DLG_A11Y * button, int selected)
{
    DLG_A11Y *result = item;

    if (item == NULL) {
	result = button;
    } else {
	const char *now = osc508_text(making->tree, "%s %d %g",
				      key_of(item),
				      (int) item->checked,
				      item->num);

	if (last_item == NULL || strcmp(last_item, now)) {
	    on_button = FALSE;
	} else if (last_button != selected) {
	    on_button = TRUE;
	}
	free(last_item);
	last_item = dlg_strclone(now);
	last_button = selected;

	if (button != NULL && on_button) {
	    result = button;
	} else if (button != NULL && selected > 0) {
	    /* the first button is what one would expect */
	    const char *hint = osc508_text(making->tree,
					   _("Enter presses %s"),
					   button->label);
	    item->description = ((item->description != NULL)
				 ? osc508_text(making->tree, "%s, %s",
					       item->description, hint)
				 : hint);
	}
    }
    return result;
}

/******************************************************************************
 * The terminal
 ******************************************************************************/

#if USE_OSC508
static void
on_demand(void *user)
{
    (void) user;
    unsent = (shown != NULL);
}

static void
on_action(void *user, const struct osc508_action *request)
{
    const PART *part = find_part(shown, NULL, request->key);

    (void) user;
    if (part != NULL && part->node != NULL) {
	switch (request->name) {
	case OSC508_ACTION_CLICK:
	    action = part->click;
	    break;
	case OSC508_ACTION_INCREMENT:
	    action = part->up;
	    break;
	case OSC508_ACTION_DECREMENT:
	    action = part->down;
	    break;
	}
    }
}
#endif

void
dlg_a11y_open(void)
{
#if USE_OSC508
    struct osc508_options options;
    int enabled = 1;

    if (client != NULL
	|| (dlg_getenv_num("DIALOG_OSC508", &enabled) && !enabled))
	return;

    memset(&options, 0, sizeof(options));
    options.name = "dialog";
    options.on_demand = on_demand;
    options.on_action = on_action;

    client = osc508_new(fileno(stdin),
			fileno(dialog_state.screen_output),
			&options);
    if (client != NULL) {
	(void) define_key(CSI_MESSAGE, KEY_CSI_MESSAGE);
	(void) define_key(OSC_MESSAGE, KEY_OSC_MESSAGE);
	osc508_start(client);
    }
#endif
}

/*
 * End the session, while the terminal still is in raw mode.  That reads the
 * terminal's last messages, which would otherwise show up in the shell.
 */
void
dlg_a11y_close(void)
{
    osc508_close(client);
    client = NULL;
    free_tree(shown);
    shown = NULL;
    unsent = FALSE;
    forget_focus();
}

/*
 * If this key is the beginning of a message from the terminal, read the rest
 * of it.
 */
bool
dlg_a11y_message(WINDOW *win, int key)
{
    bool result = FALSE;
#if USE_OSC508
    const char *start = ((key == KEY_CSI_MESSAGE)
			 ? CSI_MESSAGE
			 : ((key == KEY_OSC_MESSAGE)
			    ? OSC_MESSAGE
			    : NULL));

    if (start != NULL) {
	result = TRUE;
	if (client != NULL) {
	    enum osc508_input found = osc508_feed(client, start, strlen(start));
	    int save = wgetdelay(win);
	    int later = ERR;

	    wtimeout(win, MESSAGE_TIMEOUT);
	    while (found == OSC508_INPUT_PARTIAL && (key = wgetch(win)) != ERR) {
		if (key >= KEY_MIN) {
		    later = key;	/* the window was resized */
		} else {
		    char ch = (char) key;
		    found = osc508_feed(client, &ch, 1);
		}
	    }
	    wtimeout(win, save);
	    if (later != ERR)
		(void) ungetch(later);
	}
    }
#else
    (void) win;
    (void) key;
#endif
    return result;
}

/*
 * Have something said, in pieces which are short enough for one announcement.
 */
static void
say(char *string)
{
    while (*string != '\0') {
	size_t len = strlen(string);
	char save;

	if (len > MAX_LABEL) {	/* continue after a space, if there is one */
	    len = MAX_LABEL;
	    while (len > 1 && string[len] != ' ')
		--len;
	    if (len <= 1) {
		len = MAX_LABEL;
		while ((UCH(string[len]) & 0xc0) == 0x80)
		    --len;
	    }
	}
	save = string[len];
	string[len] = '\0';
	(void) osc508_announce(client, string, OSC508_PRIORITY_POLITE);
	string[len] = save;
	string += len;
    }
}

/*
 * Send the tree, if it has changed, after drawing what it describes.
 */
void
dlg_a11y_flush(WINDOW *win)
{
    if (unsent && client != NULL) {
	unsent = FALSE;
	if (osc508_wanted(client)) {
	    enum osc508_error code;

	    (void) wrefresh(win);
	    (void) fflush(dialog_state.screen_output);
	    code = osc508_publish(client, shown->tree);
	    if (code != OSC508_OK) {
		DLG_TRACE(("# dlg_a11y_flush: %s\n", osc508_strerror(code)));
	    }
	    if (news != NULL)
		say(news);
	}
	free(news);
	news = NULL;
    }
}

bool
dlg_a11y_asked(void)
{
    return (action != NO_CODE);
}

/*
 * If a screen reader asked for something, return the code for it in the same
 * way as for a mouse click.  Otherwise return ERR.
 */
int
dlg_a11y_action(void)
{
    int result = (action == NO_CODE) ? ERR : action;
    action = NO_CODE;
    return result;
}

/*
 * The window is about to be deleted.
 */
void
dlg_a11y_forget(const WINDOW *win)
{
    if (shown != NULL && shown->win == win) {
	free_tree(shown);
	shown = NULL;
	unsent = FALSE;
	action = NO_CODE;
	forget_focus();
    }
}

/*
 * A widget can show another on top of itself, such as a help-file.
 */
DLG_A11Y_TREE *
dlg_a11y_save(void)
{
    DLG_A11Y_TREE *result = shown;
    shown = NULL;
    return result;
}

void
dlg_a11y_restore(DLG_A11Y_TREE * saved)
{
    free_tree(shown);
    shown = saved;
    unsent = (shown != NULL);
}

/*
 * Some widgets do not read from the terminal.  Before those draw anything of
 * interest, wait until it has said if there is a screen reader.
 */
void
dlg_a11y_wait(WINDOW *win)
{
#if USE_OSC508
    static bool waited = FALSE;

    if (client != NULL && !waited) {
	int limit = SUPPORT_TIMEOUT;
	int save = wgetdelay(win);

	waited = TRUE;
	while (limit > 0 && !osc508_wanted(client)) {
	    struct timeval before, after;
	    bool unknown = (osc508_supported(client) < 0);
	    int key;

	    if (!unknown && osc508_supported(client) == 0)
		break;
	    (void) gettimeofday(&before, NULL);
	    wtimeout(win, limit);
	    key = wgetch(win);
	    (void) gettimeofday(&after, NULL);
	    limit -= (int) ((after.tv_sec - before.tv_sec) * 1000
			    + (after.tv_usec - before.tv_usec) / 1000);
	    if (key == ERR)
		break;
	    (void) dlg_a11y_message(win, key);
	    if (unknown && osc508_supported(client) > 0)
		limit = DEMAND_TIMEOUT;
	}
	wtimeout(win, save);
    }
#else
    (void) win;
#endif
}

/*
 * Have something said, for widgets which exit before anyone could read them.
 */
void
dlg_a11y_announce(WINDOW *win, const char *title, const char *string)
{
    dlg_a11y_wait(win);
    if (client != NULL && osc508_wanted(client)) {
	const char *parts[2];
	int n;

	parts[0] = title;
	parts[1] = string;
	for (n = 0; n < 2; ++n) {
	    char *copy = to_utf8(parts[n], dialog_vars.colors, FALSE);

	    trim_blanks(copy);
	    say(copy);
	    free(copy);
	}
    }
}
