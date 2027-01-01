/*
 * OSC 508 for programs that read the keyboard with ncurses. This is optional.
 *
 * ncurses reads the terminal itself, so the terminal's messages have to be told
 * apart from keys. They all start with ESC [ ? or ESC ] 508 ;, which no key
 * does, so this defines those as keys of their own. When one is pressed, the
 * rest of the message follows.
 *
 * Copy osc508_curses.h beside osc508.h, and include it in the file that reads
 * the keyboard, after ncurses. It needs ncurses, because other versions of
 * curses have no define_key. On macOS, define _DARWIN_C_SOURCE if you define
 * _POSIX_C_SOURCE or _XOPEN_SOURCE.
 *
 * Copyright (c) 2026 Henry Catalini Smith. MIT licence, see the end of osc508.h.
 */
#ifndef OSC508_CURSES_H
#define OSC508_CURSES_H

#include <curses.h>
#include <string.h>

#include "osc508.h"

/* Far from the codes that ncurses gives to keys like Alt+Delete. */
enum { OSC508_KEY_CSI = KEY_MAX + 0x1000, OSC508_KEY_OSC };

/*
 * Tells ncurses what the terminal's messages start with. Call it once, after
 * initscr or newterm and before osc508_start. Every window that reads keys needs
 * keypad(window, TRUE). With this, options.text_actions can be 1.
 */
static inline void osc508_curses_start(void)
{
	define_key("\033[?", OSC508_KEY_CSI);
	define_key("\033]508;", OSC508_KEY_OSC);
}

/*
 * Takes a key that wgetch gave, or a key code that wget_wch gave. If a message
 * from the terminal starts with it, this reads the rest from the same window,
 * passes it to osc508_feed and returns 1, so there's no key to handle. It can
 * have called on_demand and on_action. It returns 0 for any other key.
 *
 *	int key = wgetch(window);
 *	if (osc508_curses_key(client, window, key))
 *		key = ERR;
 */
static inline int osc508_curses_key(struct osc508_client *client, WINDOW *window, int key)
{
	const char *start = key == OSC508_KEY_CSI ? "\033[?" : "\033]508;";
	enum osc508_input found;
	int delay, later = ERR;

	if (key != OSC508_KEY_CSI && key != OSC508_KEY_OSC)
		return 0;
	delay = wgetdelay(window);
	wtimeout(window, 1000); /* in case the rest never comes */
	found = osc508_feed(client, start, strlen(start));
	while (found == OSC508_INPUT_PARTIAL && (key = wgetch(window)) != ERR) {
		char c = (char)key;
		if (key >= KEY_MIN)
			later = key; /* such as KEY_RESIZE */
		else
			found = osc508_feed(client, &c, 1);
	}
	wtimeout(window, delay);
	if (later != ERR)
		ungetch(later);
	return 1;
}

#endif
