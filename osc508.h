/*
 * OSC 508 for C. Make terminal programs accessible.
 *
 * OSC 508 is a draft escape sequence protocol that lets a terminal program
 * describe its interface using semantics similar to ARIA alongside each frame
 * it draws. This follows draft 0.3.17, https://osc508.github.io/spec/, and §
 * refers to its sections.
 *
 * Copy osc508.h and osc508.c into your program. They need C99, POSIX and
 * the maths library, and nothing else. A session belongs to one thread at a time.
 *
 * Copyright (c) 2026 Henry Catalini Smith. MIT licence, see the end of the file.
 */
#ifndef OSC508_H
#define OSC508_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__)
#define OSC508_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#else
#define OSC508_PRINTF(fmt, args)
#endif

/* What an element is. Roles are ARIA's (§7.6). */
enum osc508_role {
	OSC508_GENERIC,
	/* Structure */
	OSC508_GROUP, OSC508_REGION, OSC508_HEADING, OSC508_PARAGRAPH, OSC508_TEXT,
	OSC508_SEPARATOR, OSC508_TOOLBAR, OSC508_DOCUMENT, OSC508_LOG, OSC508_STATUS,
	OSC508_ALERT, OSC508_TIMER, OSC508_FIGURE, OSC508_IMAGE, OSC508_NOTE, OSC508_CODE,
	OSC508_TERMINAL,
	/* Widgets */
	OSC508_BUTTON, OSC508_LINK, OSC508_CHECKBOX, OSC508_RADIO, OSC508_RADIOGROUP,
	OSC508_SWITCH, OSC508_TEXTBOX, OSC508_SEARCHBOX, OSC508_COMBOBOX, OSC508_SLIDER,
	OSC508_SPINBUTTON, OSC508_PROGRESSBAR, OSC508_METER, OSC508_SCROLLBAR,
	/* Composite */
	OSC508_LIST, OSC508_LISTITEM, OSC508_LISTBOX, OSC508_OPTION, OSC508_MENU,
	OSC508_MENUBAR, OSC508_MENUITEM, OSC508_MENUITEMCHECKBOX, OSC508_MENUITEMRADIO,
	OSC508_TABLIST, OSC508_TAB, OSC508_TABPANEL, OSC508_TREE, OSC508_TREEITEM,
	OSC508_TABLE, OSC508_GRID, OSC508_ROW, OSC508_ROWGROUP, OSC508_CELL,
	OSC508_GRIDCELL, OSC508_COLUMNHEADER, OSC508_ROWHEADER,
	/* Windows */
	OSC508_DIALOG, OSC508_ALERTDIALOG, OSC508_TOOLTIP
};

/* The standard actions (§9.1). Combine the ones an element accepts with |. */
enum {
	OSC508_CLICK = 1 << 0,
	OSC508_FOCUS = 1 << 1,
	OSC508_EXPAND = 1 << 2,
	OSC508_COLLAPSE = 1 << 3,
	OSC508_INCREMENT = 1 << 4,
	OSC508_DECREMENT = 1 << 5,
	OSC508_SCROLL_INTO_VIEW = 1 << 6,
	OSC508_SCROLL_UP = 1 << 7,
	OSC508_SCROLL_DOWN = 1 << 8,
	OSC508_SHOW_CONTEXT_MENU = 1 << 9,
	OSC508_DISMISS = 1 << 10,
	OSC508_CUSTOM = 1 << 11, /* set for you when there are custom_actions */
	/* These two need text_actions in the options. */
	OSC508_SET_VALUE = 1 << 12,
	OSC508_SET_SELECTION = 1 << 13
};

/*
 * A true or false that can also be left out, which is what zero does. "Not
 * selected" and "can't be selected" are different things.
 */
enum osc508_state {
	OSC508_UNSET,
	OSC508_FALSE,
	OSC508_TRUE,
	OSC508_MIXED /* for checked only */
};

/* OSC508_TRUE or OSC508_FALSE. */
#define OSC508_BOOL(condition) ((condition) ? OSC508_TRUE : OSC508_FALSE)

/* How changes to an element are announced (§7.4). */
enum osc508_live {
	OSC508_LIVE_UNSET,
	OSC508_LIVE_OFF,
	OSC508_LIVE_POLITE,
	OSC508_LIVE_ASSERTIVE
};

/* An action of the program's own (§9.2). The id is 1 to 65535. */
struct osc508_custom_action {
	int id;
	const char *label;
};

/*
 * One control (§7.3). Make it with osc508_add, then fill in what applies. Zero
 * leaves a field out.
 *
 * Text is UTF-8. It isn't copied, so it has to last for as long as the tree.
 * osc508_text copies it into the tree if it wouldn't.
 */
struct osc508_element {
	enum osc508_role role;
	const char *label;
	/*
	 * The element's text. An empty one is sent for a textbox, a searchbox, and
	 * an element with a caret or with OSC508_SET_VALUE and no number. A
	 * combobox that the user types in needs one of those, or the terminal takes
	 * it for one that only opens a menu.
	 */
	const char *value;
	const char *description;
	const char *placeholder;
	const char *lang;

	unsigned actions;
	const struct osc508_custom_action *custom_actions;
	size_t custom_action_count;

	enum osc508_state selected, checked, expanded, pressed;

	/* True or false. */
	unsigned busy : 1;
	unsigned disabled : 1;
	unsigned required : 1;
	unsigned invalid : 1;
	unsigned secret : 1; /* a password, whose value is never sent */
	unsigned multiline : 1;
	unsigned multiselectable : 1;
	unsigned readonly : 1;

	/*
	 * pos counts from 1. size can be more than the elements present, for long
	 * lists that only include what's on screen.
	 */
	long pos, size;
	long level;
	long rows, cols;

	enum osc508_live live;

	/* Keys of other elements in the tree. */
	const char *labelled_by[4];
	const char *described_by[4];
	const char *controls[4];
	const char *active;

	/* Set these with the functions below, because they can be zero. */
	unsigned has;
	double num, min, max, step;
	long row, col;
	long anchor, caret;
	int bounds[4];
};

/* A number, such as how far along a progress bar is, and what it can be. */
void osc508_set_number(struct osc508_element *, double num, double min, double max);
/* How much the number changes at a time. */
void osc508_set_step(struct osc508_element *, double step);
/* A caret, or a selection from anchor to caret, in code points into value. */
void osc508_set_selection(struct osc508_element *, long anchor, long caret);
/* A place in a table or grid, counted from 0. */
void osc508_set_cell(struct osc508_element *, long row, long col);
/*
 * A rectangle of cells, relative to the program's region: the whole screen for
 * a fullscreen program. Terminals use it to show what a screen reader is
 * reading, so give it to the focused element and to those that take actions.
 */
void osc508_set_bounds(struct osc508_element *, int col, int row, int cols, int rows);

/* The program's whole interface, as it is on screen now. */
struct osc508_tree {
	/*
	 * The key of the element the user's attention is on. NULL, or one that
	 * isn't in the tree, means the root.
	 */
	const char *focus;
	/* Set to add the tree to the terminal's text, not replace it (§11.3). */
	int supplement;
	/*
	 * For inline programs, the rows it draws in, and which of them the cursor
	 * is on once a frame is drawn: 1 for the first, 0 for the last (§7.5).
	 */
	int region_rows;
	int region_cursor;

	struct osc508_arena *arena; /* private */
};

/* An empty tree, or NULL without memory for it. */
struct osc508_tree *osc508_tree_new(void);
/* Frees a tree, its elements, and the text that osc508_text made. */
void osc508_tree_free(struct osc508_tree *);

/*
 * Adds an element to the end of a parent. The first one is the root, and has no
 * parent.
 *
 * The key names the element, and has to be the same from one tree to the next
 * for the terminal to see it as the same element. Use something that belongs to
 * the thing shown, such as a file's path, rather than its row. Keys are unique
 * in the whole tree. An element without one is named after its parent and place
 * in it, and so is one whose key is already taken. The key is copied.
 *
 * This never returns NULL. If there's no memory, publishing the tree says so.
 */
struct osc508_element *osc508_add(struct osc508_tree *, struct osc508_element *parent,
				  enum osc508_role, const char *key);

/* Text that lasts as long as the tree, as printf makes it. Never NULL. */
const char *osc508_text(struct osc508_tree *, const char *format, ...) OSC508_PRINTF(2, 3);

/* Something a screen reader or another consumer asked the program to do. */
struct osc508_action {
	/* The key of the element to act on. */
	const char *key;
	/* One of the standard actions. */
	unsigned name;
	/* For OSC508_CUSTOM. */
	int custom_id;
	/*
	 * For OSC508_SET_VALUE: text or, if value is NULL, a number. Text has no
	 * control characters, except for line breaks and tabs if the element is
	 * multiline.
	 */
	const char *value;
	double num;
	/* For OSC508_SET_SELECTION. */
	long anchor, caret;
};

/* Only name is needed. */
struct osc508_options {
	/* The program's display name. */
	const char *name;
	/* Passed to the callbacks. */
	void *user;
	/*
	 * Called from osc508_feed when the terminal starts wanting trees, or needs
	 * a whole one again. Publish the tree of what's on screen.
	 */
	void (*on_demand)(void *user);
	/*
	 * Called from osc508_feed when a consumer acts on an element. What the
	 * action points to lasts until the callback returns. If it's NULL, the
	 * terminal isn't told that actions are welcome.
	 */
	void (*on_action)(void *user, const struct osc508_action *);
	/*
	 * Set if the program's input parser passes OSC sequences to osc508_feed. If
	 * not, text actions aren't asked for (§9.3).
	 */
	int text_actions;
};

/* What osc508_feed found. */
enum osc508_input {
	/* Something else was in there, so it's for the program to handle. */
	OSC508_OTHER,
	/* Nothing but whole messages from the terminal, which can be dropped. */
	OSC508_MESSAGE,
	/*
	 * It ends partway through a sequence. A program that reads one byte at a
	 * time, and knows the sequence is the terminal's, keeps going until it gets
	 * one of the others.
	 */
	OSC508_PARTIAL
};

enum osc508_error {
	OSC508_OK,
	OSC508_ERR_NO_ROOT,
	OSC508_ERR_TOO_DEEP,          /* more than 64 levels */
	OSC508_ERR_TOO_MANY_NODES,    /* more than the terminal takes */
	OSC508_ERR_TOO_MANY_CHILDREN, /* more than 2000 in one element */
	OSC508_ERR_TOO_LARGE,         /* more bytes than the terminal takes */
	OSC508_ERR_MEMORY,
	OSC508_ERR_WRITE /* the terminal can't be written to: see errno */
};

/* The program's side of a session. */
struct osc508;

/*
 * Makes a session that reads the terminal from the file descriptor in, and
 * writes to out. The options are copied, except for user. Nothing is written
 * until osc508_start. Returns NULL without memory for it.
 *
 * in is only read by osc508_suspend and osc508_close. Everything else comes
 * through osc508_feed.
 */
struct osc508 *osc508_new(int in, int out, const struct osc508_options *);

/*
 * Asks the terminal whether it supports the protocol. The answer comes in
 * through osc508_feed, and starts the session.
 */
void osc508_start(struct osc508 *);

/*
 * Takes the program's input, which can be split anywhere, and looks for the
 * terminal's messages in it.
 */
enum osc508_input osc508_feed(struct osc508 *, const char *input, size_t length);

/* 1 if the terminal supports the protocol, 0 if not, -1 if it hasn't said. */
int osc508_supported(const struct osc508 *);

/*
 * Whether anything is reading trees. It's cheap, so check it before building
 * one.
 */
int osc508_wanted(const struct osc508 *);

/*
 * Sends what has changed since the last tree. Call it after drawing a frame,
 * once the frame has been written to the terminal. It does nothing if nothing
 * has changed, or if no one wants trees. The tree is still the caller's.
 *
 * After an error, the terminal still has the last tree that could be sent.
 */
enum osc508_error osc508_publish(struct osc508 *, const struct osc508_tree *);

/*
 * Asks for something to be said that isn't on screen as an element, such as
 * "Copied to clipboard" (§4). Where it is on screen, use a status element. An
 * assertive one interrupts. It does nothing if no one wants trees.
 */
enum osc508_error osc508_announce(struct osc508 *, const char *text, int assertive);

/*
 * Ends the session before the program hands the terminal to another, such as an
 * editor, or stops itself (§6.4). It reads and drops input until the terminal
 * has sent its last messages, or for a second (§6.6), so call it while the
 * terminal is still in raw mode: before endwin, for example.
 */
void osc508_suspend(struct osc508 *);
/* Starts a session again after osc508_suspend. */
void osc508_resume(struct osc508 *);

/* Ends the session as osc508_suspend does, and frees it. NULL does nothing. */
void osc508_close(struct osc508 *);

/* What an error means, in English. */
const char *osc508_strerror(enum osc508_error);

/*
 * Writes a tree out for a test to compare, one element to a line, without a
 * terminal (§11.5):
 *
 *     group "Files"
 *       option "main.go" selected 1/2 [click] *
 *
 * The focus is marked with a star. Free the result. Don't log it: it has
 * everything that's on screen in it (§12.4). Returns NULL without memory.
 */
char *osc508_format(const struct osc508_tree *);

#ifdef __cplusplus
}
#endif

/*
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
#endif
