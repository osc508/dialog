/*
 *  dlg_a11y.h -- describe widgets to screen readers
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

#ifndef DLG_A11Y_H_included
#define DLG_A11Y_H_included 1

#include <dialog.h>
#include <osc508.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Screen readers see a terminal as rows of characters.  OSC 508 is a draft
 * protocol (https://osc508.github.io/spec/) which lets a program tell the
 * terminal what is on the screen:  this is a checkbox, it is checked, and it
 * has the focus.  Terminals which do not support it are sent only the question
 * whether they do.
 *
 * Before a widget waits for a key, it describes itself as a tree:
 *
 *	if ((top = dlg_a11y_begin(dialog, OSC508_ROLE_DIALOG, title, prompt)) != 0) {
 *	    ...add the parts of the widget to top...
 *	    dlg_a11y_end(focus);
 *	}
 *
 * dlg_getc() sends the tree, once the window has been drawn.  When a screen
 * reader clicks on something, the widget gets the code which a mouse click
 * there would give.
 */
typedef struct osc508_element DLG_A11Y;
typedef struct _dlg_a11y_tree DLG_A11Y_TREE;

/* the session with the terminal, from init_dialog() to end_dialog() */
extern void dlg_a11y_open(void);
extern void dlg_a11y_close(void);

/* describing a widget: dlg_a11y_begin() returns null if there is no need to */
extern DLG_A11Y *dlg_a11y_begin(WINDOW * /*win*/, enum osc508_role /*role*/, const char * /*title*/, const char * /*prompt*/);
extern void dlg_a11y_end(DLG_A11Y * /*focus*/);

/* names are unique in the widget, together with the index if it is not -1 */
extern DLG_A11Y *dlg_a11y_add(DLG_A11Y * /*parent*/, enum osc508_role /*role*/, const char * /*name*/, int /*index*/);
extern const char *dlg_a11y_key(const char * /*name*/);
extern DLG_A11Y *dlg_a11y_buttons(DLG_A11Y * /*parent*/, const char ** /*labels*/, int /*selected*/);
extern DLG_A11Y *dlg_a11y_item(DLG_A11Y * /*list*/, enum osc508_role /*role*/, const DIALOG_LISTITEM * /*item*/, int /*index*/);
extern void dlg_a11y_lines(DLG_A11Y * /*parent*/, WINDOW * /*win*/, int /*rows*/, bool /*news*/);

extern const char *dlg_a11y_text(const char * /*string*/);
extern void dlg_a11y_edit(DLG_A11Y * /*node*/, const char * /*string*/, int /*chr_offset*/, bool /*hidden*/);
extern void dlg_a11y_bounds(DLG_A11Y * /*node*/, WINDOW * /*win*/, int /*y*/, int /*x*/, int /*height*/, int /*width*/);
extern void dlg_a11y_name(DLG_A11Y * /*node*/);
extern void dlg_a11y_number(DLG_A11Y * /*node*/, int /*number*/, int /*low*/, int /*high*/);
extern void dlg_a11y_click(DLG_A11Y * /*node*/, int /*code*/);
extern void dlg_a11y_steps(DLG_A11Y * /*node*/, int /*up*/, int /*down*/);
extern void dlg_a11y_pages(DLG_A11Y * /*node*/, int /*up*/, int /*down*/);
extern DLG_A11Y *dlg_a11y_focus(DLG_A11Y * /*item*/, DLG_A11Y * /*button*/, int /*selected*/);

/* for widgets which do not wait for a key */
extern void dlg_a11y_wait(WINDOW * /*win*/);
extern void dlg_a11y_flush(WINDOW * /*win*/);
extern void dlg_a11y_announce(WINDOW * /*win*/, const char * /*title*/, const char * /*string*/);

/* for dlg_getc() and the like */
extern bool dlg_a11y_message(WINDOW * /*win*/, int /*key*/);
extern bool dlg_a11y_asked(void);
extern int dlg_a11y_action(void);
extern bool dlg_mouse_find_button(int /*code*/, int * /*y*/, int * /*x*/, int * /*width*/);
extern void dlg_a11y_forget(const WINDOW * /*win*/);
extern DLG_A11Y_TREE *dlg_a11y_save(void);
extern void dlg_a11y_restore(DLG_A11Y_TREE * /*saved*/);

#ifdef __cplusplus
}
#endif
#endif				/* DLG_A11Y_H_included */
