/*
 * OSC 508 for C. See osc508.h for how to use it.
 *
 * Copyright (c) 2026 Henry Catalini Smith. MIT licence, see osc508.h.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200112L
#endif

#include "osc508.h"

#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>
#include <wchar.h>

/* Limits that hold whatever the terminal advertises (§13). */
#define MAX_DEPTH 64
#define MAX_CHILDREN 2000
#define MAX_TEXT 1024
#define MAX_VALUE (16 * 1024)
#define MAX_CUSTOM_ACTIONS 16
/* The most columns or rows a terminal can have. */
#define MAX_CELLS 65535

/* What every terminal has to accept (§5.1). */
#define MIN_CHUNK (4 * 1024)
#define MIN_MESSAGE (256 * 1024)
#define MIN_NODES 2000

/*
 * How many times the terminal can lose its place among incremental updates
 * before the rest of the session is full ones (§8.4).
 */
#define RESYNCS_BEFORE_FULL 3

/* How long to wait for the terminal's last messages, in milliseconds (§6.6). */
#define DRAIN_TIMEOUT 1000

/*
 * The longest sequence worth keeping: a set_value with the longest value there
 * can be, in base64 and with every byte escaped.
 */
#define MAX_INBOUND ((size_t)6 * MAX_VALUE * 4 / 3 + 256)

/* Asks whether the terminal supports the protocol (§6.1). */
#define QUERY "\033[?2508$p"
/*
 * A question every terminal answers, so that no answer to the one before it
 * means no (§6.1), and its answer to this one comes last (§6.6).
 */
#define FENCE "\033[c"
#define ENABLE "\033[?2508h"
#define ENABLE_ACTIONS "\033[?2509h"
#define ENABLE_TEXT_ACTIONS "\033[?2510h"
#define DISABLE "\033[?2508l"

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

static const char *const role_names[] = {
	"generic", "group", "region", "heading", "paragraph", "text", "separator", "toolbar",
	"document", "log", "status", "alert", "timer", "figure", "image", "note", "code",
	"terminal", "button", "link", "checkbox", "radio", "radiogroup", "switch", "textbox",
	"searchbox", "combobox", "slider", "spinbutton", "progressbar", "meter", "scrollbar",
	"list", "listitem", "listbox", "option", "menu", "menubar", "menuitem",
	"menuitemcheckbox", "menuitemradio", "tablist", "tab", "tabpanel", "tree", "treeitem",
	"table", "grid", "row", "rowgroup", "cell", "gridcell", "columnheader", "rowheader",
	"dialog", "alertdialog", "tooltip",
};

/* In the order of their bits. The first 12 are sent as numbers, from 1. */
static const char *const action_names[] = {
	"click", "focus", "expand", "collapse", "increment", "decrement", "scroll_into_view",
	"scroll_up", "scroll_down", "show_context_menu", "dismiss", "custom",
	"set_value", "set_selection",
};
#define NUMERIC_ACTIONS 12

static const char *const popup_names[] = { NULL, "menu", "listbox", "tree", "grid", "dialog" };

static const char *const orientation_names[] = { NULL, "horizontal", "vertical" };

static const char *const live_names[] = { NULL, "off", "polite", "assertive" };

/* What is set in an element's has. */
enum {
	HAS_NUMBER = 1 << 0,
	HAS_STEP = 1 << 1,
	HAS_SELECTION = 1 << 2,
	HAS_CELL = 1 << 3,
	HAS_BOUNDS = 1 << 4
};

/* NULL for one that's left out, or that isn't one. */
static const char *popup_name(enum osc508_popup popup)
{
	return (size_t)popup < COUNT(popup_names) ? popup_names[popup] : NULL;
}

/* NULL for one that's left out, or that isn't one. */
static const char *orientation_name(enum osc508_orientation orientation)
{
	return (size_t)orientation < COUNT(orientation_names) ? orientation_names[orientation] : NULL;
}

static const char *role_name(enum osc508_role role)
{
	return (size_t)role < COUNT(role_names) ? role_names[role] : role_names[0];
}

/* Bytes that grow. After running out of memory, it stays empty. */
struct buffer {
	char *data;
	size_t length, size;
	int failed;
};

static void buffer_free(struct buffer *b)
{
	free(b->data);
	memset(b, 0, sizeof *b);
}

static void put(struct buffer *b, const char *data, size_t length)
{
	if (b->failed)
		return;
	if (length >= b->size - b->length) {
		size_t size = b->size ? b->size : 256;
		char *grown;
		while (size - b->length <= length) {
			if (size > SIZE_MAX / 2) {
				b->failed = 1;
				return;
			}
			size *= 2;
		}
		grown = realloc(b->data, size);
		if (!grown) {
			b->failed = 1;
			return;
		}
		b->data = grown;
		b->size = size;
	}
	if (length)
		memcpy(b->data + b->length, data, length);
	b->length += length;
	b->data[b->length] = '\0';
}

static void puts_to(struct buffer *b, const char *s)
{
	put(b, s, strlen(s));
}

/* A real number, as JSON has it whatever the locale. */
static void put_number(struct buffer *b, double number)
{
	char text[40];
	const char *point = localeconv()->decimal_point;
	char *found;
	int length = snprintf(text, sizeof text, "%.17g", number);
	/* The shortest of these that means the same number. */
	int digits;
	int whole = fabs(number) < 1e15 && number == (double)(long long)number;
	if (whole)
		length = snprintf(text, sizeof text, "%.0f", number); /* 10, not 1e+01 */
	for (digits = 1; digits < 17 && !whole; digits++) {
		char shorter[40];
		snprintf(shorter, sizeof shorter, "%.*g", digits, number);
		if (strtod(shorter, NULL) == number) {
			length = snprintf(text, sizeof text, "%s", shorter);
			break;
		}
	}
	found = *point ? strstr(text, point) : NULL;
	if (found) {
		put(b, text, (size_t)(found - text));
		put(b, ".", 1);
		puts_to(b, found + strlen(point));
	} else {
		put(b, text, (size_t)length);
	}
}

static void put_integer(struct buffer *b, unsigned long number)
{
	char text[24];
	put(b, text, (size_t)snprintf(text, sizeof text, "%lu", number));
}

/* Text */

/*
 * Reads a character of UTF-8, and moves on. A byte that isn't part of one gives
 * U+FFFD.
 */
static uint32_t next_character(const unsigned char **s)
{
	static const uint32_t smallest[] = { 0, 0x80, 0x800, 0x10000 };
	const unsigned char *p = *s;
	uint32_t c = *p++;
	int more = c < 0x80 ? 0 : c >= 0xf0 && c < 0xf8 ? 3 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xc0 && c < 0xe0 ? 1 : -1;
	int i;
	*s = p;
	if (more == 0)
		return c;
	if (more < 0)
		return 0xfffd;
	c &= 0x3fu >> more;
	for (i = 0; i < more; i++) {
		if ((p[i] & 0xc0) != 0x80) /* stops at the end, which is 0 */
			return 0xfffd;
		c = c << 6 | (p[i] & 0x3f);
	}
	if (c < smallest[more] || c > 0x10ffff || (c >= 0xd800 && c < 0xe000))
		return 0xfffd;
	*s = p + more;
	return c;
}

static size_t encode_character(uint32_t c, char out[4])
{
	if (c < 0x80) {
		out[0] = (char)c;
		return 1;
	}
	if (c < 0x800) {
		out[0] = (char)(0xc0 | c >> 6);
		out[1] = (char)(0x80 | (c & 0x3f));
		return 2;
	}
	if (c < 0x10000) {
		out[0] = (char)(0xe0 | c >> 12);
		out[1] = (char)(0x80 | (c >> 6 & 0x3f));
		out[2] = (char)(0x80 | (c & 0x3f));
		return 3;
	}
	out[0] = (char)(0xf0 | c >> 18);
	out[1] = (char)(0x80 | (c >> 12 & 0x3f));
	out[2] = (char)(0x80 | (c >> 6 & 0x3f));
	out[3] = (char)(0x80 | (c & 0x3f));
	return 4;
}

/* Whether a character isn't allowed in text (§12.1). */
static int is_control(uint32_t c, int lines)
{
	if (lines && (c == '\n' || c == '\t'))
		return 0;
	return c < 0x20 || (c >= 0x7f && c < 0xa0);
}

/*
 * Writes text, as JSON if it's quoted, and returns its length in characters.
 * Each control character becomes a space, so offsets into the text still hold.
 * Text that's too long is cut rather than refused, without splitting a
 * character.
 */
static long put_clean(struct buffer *b, const char *text, size_t limit, int lines, int quoted)
{
	static const char ellipsis[] = "\xe2\x80\xa6";
	const unsigned char *s;
	size_t size = 0;
	long characters = 0, fitting = 0, i;
	int cut = 0;

	/* How many characters fit, with and without room for an ellipsis. */
	for (s = (const unsigned char *)text; *s;) {
		char encoded[4];
		uint32_t c = next_character(&s);
		size += is_control(c, lines) ? 1 : encode_character(c, encoded);
		if (size > limit) {
			cut = 1;
			break;
		}
		characters++;
		if (size <= limit - (sizeof ellipsis - 1))
			fitting = characters;
	}
	if (cut)
		characters = fitting;

	if (quoted)
		put(b, "\"", 1);
	s = (const unsigned char *)text;
	for (i = 0; i < characters; i++) {
		char encoded[4];
		uint32_t c = next_character(&s);
		if (is_control(c, lines))
			c = ' ';
		if (quoted && c == '\n')
			put(b, "\\n", 2);
		else if (quoted && c == '\t')
			put(b, "\\t", 2);
		else {
			if (quoted && (c == '"' || c == '\\'))
				put(b, "\\", 1);
			put(b, encoded, encode_character(c, encoded));
		}
	}
	if (cut) {
		puts_to(b, ellipsis);
		characters++;
	}
	if (quoted)
		put(b, "\"", 1);
	return characters;
}

static long put_text(struct buffer *b, const char *text, size_t limit, int lines)
{
	return put_clean(b, text, limit, lines, 1);
}

/* Trees */

/* Memory that's freed all at once. */
struct block {
	struct block *next;
	/* So that what follows is aligned for anything. */
	union {
		long double number;
		void *pointer;
		uint64_t integer;
	} data[1];
};

/* An element, with what the program doesn't need to see. */
struct placed {
	struct osc508_element element; /* first, so that one is the other */
	const char *key;
	struct placed *first, *last, *next;
	size_t children;
};

struct osc508_arena {
	struct block *blocks;
	struct placed *root;
	int failed;
	/* Given to the program when there's no memory for the real thing. */
	struct placed spare;
};

static void *arena_alloc(struct osc508_arena *arena, size_t size)
{
	struct block *block = NULL;
	if (size <= SIZE_MAX - sizeof *block)
		block = calloc(1, offsetof(struct block, data) + size);
	if (!block) {
		arena->failed = 1;
		return NULL;
	}
	block->next = arena->blocks;
	arena->blocks = block;
	return block->data;
}

struct osc508_tree *osc508_tree_new(void)
{
	struct osc508_tree *tree = calloc(1, sizeof *tree);
	if (!tree)
		return NULL;
	tree->arena = calloc(1, sizeof *tree->arena);
	if (!tree->arena) {
		free(tree);
		return NULL;
	}
	return tree;
}

void osc508_tree_free(struct osc508_tree *tree)
{
	struct block *block, *next;
	if (!tree)
		return;
	for (block = tree->arena->blocks; block; block = next) {
		next = block->next;
		free(block);
	}
	free(tree->arena);
	free(tree);
}

void osc508_set_region(struct osc508_tree *tree, int rows, int cursor)
{
	tree->region_rows = rows;
	tree->region_cursor = cursor;
}

struct osc508_element *osc508_add(struct osc508_tree *tree, struct osc508_element *parent,
				  enum osc508_role role, const char *key)
{
	struct osc508_arena *arena = tree->arena;
	struct placed *in = (struct placed *)parent;
	size_t length = key ? strlen(key) + 1 : 0;
	struct placed *added = arena_alloc(arena, sizeof *added + length);
	if (!added) {
		memset(&arena->spare, 0, sizeof arena->spare);
		return &arena->spare.element;
	}
	added->element.role = role;
	if (key) {
		char *copy = (char *)(added + 1);
		memcpy(copy, key, length);
		added->key = copy;
	}
	if (!in)
		in = arena->root;
	if (!in) {
		arena->root = added;
		return &added->element;
	}
	if (in->last)
		in->last->next = added;
	else
		in->first = added;
	in->last = added;
	in->children++;
	return &added->element;
}

/* The tree's own copy of a key, if something inside has it. */
static const char *shown_key(const struct placed *in, const char *key)
{
	const struct placed *child;
	for (child = in->first; child; child = child->next) {
		const char *found = child->key && strcmp(child->key, key) == 0 ? child->key : shown_key(child, key);
		if (found)
			return found;
	}
	return NULL;
}

const char *osc508_connect_list(struct osc508_element *field, const struct osc508_element *list,
				const char *current, int at_item)
{
	const struct placed *in = (const struct placed *)list;
	const char *item = in && current ? shown_key(in, current) : NULL;
	if (field->role == OSC508_ROLE_COMBOBOX)
		field->expanded = OSC508_BOOL(list);
	memset(field->controls, 0, sizeof field->controls);
	if (in)
		field->controls[0] = in->key;
	field->active_descendant = at_item ? NULL : item;
	return at_item && item ? item : ((const struct placed *)field)->key;
}

const char *osc508_text(struct osc508_tree *tree, const char *format, ...)
{
	va_list args;
	int length;
	char *text;
	va_start(args, format);
	length = vsnprintf(NULL, 0, format, args);
	va_end(args);
	if (length < 0)
		return "";
	text = arena_alloc(tree->arena, (size_t)length + 1);
	if (!text)
		return "";
	va_start(args, format);
	vsnprintf(text, (size_t)length + 1, format, args);
	va_end(args);
	return text;
}

char *osc508_utf8(const char *text)
{
	size_t left = strlen(text);
	char *copy = left < SIZE_MAX / 4 ? malloc(4 * left + 1) : NULL;
	char *to = copy;
	mbstate_t state;

	if (!copy)
		return NULL;
	memset(&state, 0, sizeof state);
	while (left > 0) {
		wchar_t wide = 0;
		size_t length = mbrtowc(&wide, text, left, &state);
		uint32_t c = (uint32_t)wide;
		if (length == 0 || length > left) {
			memset(&state, 0, sizeof state);
			length = 1;
			c = 0xfffd;
		}
		if (c > 0x10ffff || (c >= 0xd800 && c < 0xe000))
			c = 0xfffd;
		to += encode_character(c, to);
		text += length;
		left -= length;
	}
	*to = '\0';
	return copy;
}

static const char *skip_range(const char *s, char from, char to)
{
	while (*s >= from && *s <= to)
		s++;
	return s;
}

/*
 * Where an escape sequence ends, from after its escape character. One that never
 * ends loses only its first character.
 */
static const char *after_escape(const char *start)
{
	const char *s;
	if (*start == '[') {
		s = skip_range(skip_range(start + 1, '0', '?'), ' ', '/');
		if (*s >= '@' && *s <= '~')
			return s + 1;
	} else if (*start && strchr("]PX^_", *start)) {
		s = start + strcspn(start, "\a\033");
		if (*s == '\a')
			return s + 1;
		if (*s && s[1] == '\\')
			return s + 2;
	}
	s = skip_range(start, ' ', '/');
	return *s >= '0' && *s <= '~' ? s + 1 : start;
}

/* Whether a character is a space, or stands for one in a label. */
static int is_gap(uint32_t c)
{
	return is_control(c, 0) || c == ' ' || c == 0xa0 || c == 0x1680 ||
	       (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f ||
	       c == 0x205f || c == 0x3000 || (c >= 0x2500 && c <= 0x259f);
}

char *osc508_one_line(char *text)
{
	const unsigned char *s;
	const char *from = text;
	char *to = text;

	while (*from) {
		if (*from == '\033' && after_escape(from + 1) > from + 1)
			from = after_escape(from + 1);
		else
			*to++ = *from++;
	}
	*to = '\0';

	to = text;
	for (s = (const unsigned char *)text; *s;) {
		const unsigned char *word = s, *end = s;
		uint32_t first = 0;
		int length = 0;
		while (*s) {
			uint32_t c = next_character(&s);
			if (is_gap(c))
				break;
			if (!length++)
				first = c;
			end = s;
		}
		if (!length || (length == 1 && first >= 0x2800 && first <= 0x28ff))
			continue;
		if (to > text)
			*to++ = ' ';
		memmove(to, word, (size_t)(end - word));
		to += end - word;
	}
	*to = '\0';
	return text;
}

int osc508_next_part(const char **text, char part[OSC508_PART_SIZE])
{
	static const char spaces[] = "\t\n\v\f\r ";
	const char *start = *text;
	size_t length, end, cut;

	for (;;) {
		length = strlen(start);
		if (!length) {
			*text = start;
			return 0;
		}
		if (length < OSC508_PART_SIZE) {
			memcpy(part, start, length + 1);
			*text = start + length;
			return 1;
		}
		end = MAX_TEXT;
		while (end > MAX_TEXT - 4 && ((unsigned char)start[end] & 0xc0) == 0x80)
			end--;
		cut = end;
		if (!strchr(spaces, start[end])) {
			size_t line = end, space = end;
			while (line > 0 && start[line - 1] != '\n')
				line--;
			while (space > 0 && !strchr(spaces, start[space - 1]))
				space--;
			if (line > MAX_TEXT / 2)
				cut = line - 1;
			else if (space > 0)
				cut = space - 1;
		}
		length = cut;
		while (length > 0 && strchr(spaces, start[length - 1]))
			length--;
		memcpy(part, start, length);
		part[length] = '\0';
		start += cut;
		start += strspn(start, spaces);
		if (length) {
			*text = start;
			return 1;
		}
	}
}

long osc508_code_points(const char *text, size_t bytes)
{
	const unsigned char *s = (const unsigned char *)text;
	long count = 0;
	while (*s && (size_t)(s - (const unsigned char *)text) < bytes) {
		next_character(&s);
		count++;
	}
	return count;
}

size_t osc508_byte_index(const char *text, long code_points)
{
	const unsigned char *s = (const unsigned char *)text;
	while (*s && code_points-- > 0)
		next_character(&s);
	return (size_t)(s - (const unsigned char *)text);
}

void osc508_set_number(struct osc508_element *e, double num, double min, double max)
{
	e->priv.has |= HAS_NUMBER;
	e->priv.num = num;
	e->priv.min = min;
	e->priv.max = max;
}

void osc508_set_step(struct osc508_element *e, double step)
{
	e->priv.has |= HAS_STEP;
	e->priv.step = step;
}

void osc508_set_selection(struct osc508_element *e, long anchor, long caret)
{
	e->priv.has |= HAS_SELECTION;
	e->priv.anchor = anchor;
	e->priv.caret = caret;
}

void osc508_set_cell(struct osc508_element *e, long row, long col)
{
	e->priv.has |= HAS_CELL;
	e->priv.row = row;
	e->priv.col = col;
}

void osc508_set_bounds(struct osc508_element *e, int col, int row, int cols, int rows)
{
	e->priv.has |= HAS_BOUNDS;
	e->priv.bounds[0] = col;
	e->priv.bounds[1] = row;
	e->priv.bounds[2] = cols;
	e->priv.bounds[3] = rows;
}

/* Where a span of cells ends. */
static long long span_end(int start, int length)
{
	return (long long)start + length;
}

void osc508_clip_bounds(struct osc508_element *e, int col, int row, int cols, int rows)
{
	const int *b = e->priv.bounds;
	int left, top;
	long long right, bottom;
	if (!(e->priv.has & HAS_BOUNDS))
		return;
	left = b[0] > col ? b[0] : col;
	top = b[1] > row ? b[1] : row;
	right = span_end(b[0], b[2]) < span_end(col, cols) ? span_end(b[0], b[2]) : span_end(col, cols);
	bottom = span_end(b[1], b[3]) < span_end(row, rows) ? span_end(b[1], b[3]) : span_end(row, rows);
	if (right > left && bottom > top)
		osc508_set_bounds(e, left, top, (int)(right - left), (int)(bottom - top));
	else
		e->priv.has &= ~(unsigned)HAS_BOUNDS;
}

void osc508_union_bounds(struct osc508_element *e, int col, int row, int cols, int rows)
{
	const int *b = e->priv.bounds;
	int left, top;
	long long right, bottom, width, height;
	if (cols <= 0 || rows <= 0)
		return;
	if (!(e->priv.has & HAS_BOUNDS) || b[2] <= 0 || b[3] <= 0) {
		osc508_set_bounds(e, col, row, cols, rows);
		return;
	}
	left = b[0] < col ? b[0] : col;
	top = b[1] < row ? b[1] : row;
	right = span_end(b[0], b[2]) > span_end(col, cols) ? span_end(b[0], b[2]) : span_end(col, cols);
	bottom = span_end(b[1], b[3]) > span_end(row, rows) ? span_end(b[1], b[3]) : span_end(row, rows);
	width = right - left;
	height = bottom - top;
	osc508_set_bounds(e, left, top, width < INT_MAX ? (int)width : INT_MAX, height < INT_MAX ? (int)height : INT_MAX);
}

/* Whether the element's value can have more than one line. */
static int has_lines(const struct osc508_element *e)
{
	return e->multiline || e->role == OSC508_ROLE_DOCUMENT || e->role == OSC508_ROLE_CODE || e->role == OSC508_ROLE_LOG;
}

/*
 * Whether an empty value means that a field is empty, rather than that the
 * element has no value. A combobox needs a caret or set_value to count, because
 * one that only opens a menu isn't a text field (§7.10).
 */
static int is_field(const struct osc508_element *e)
{
	return e->role == OSC508_ROLE_TEXTBOX || e->role == OSC508_ROLE_SEARCHBOX || (e->priv.has & HAS_SELECTION) ||
	       ((e->actions & OSC508_ACTION_SET_VALUE) && !(e->priv.has & HAS_NUMBER));
}

/*
 * Whether the element has a value to send. For most elements an empty one is
 * none, but an empty status says that there's no message now.
 */
static int has_value(const struct osc508_element *e)
{
	return (e->value && (*e->value || e->role == OSC508_ROLE_STATUS)) || is_field(e);
}

/* Sessions */

/* An element as it was sent, and what's needed to check actions on it. */
struct form {
	char *json; /* NULL if it isn't in the tree */
	size_t length;
	unsigned actions;
	int lines;
	int custom[MAX_CUSTOM_ACTIONS];
	int custom_count;
};

/* A key and its id, which stay together so the terminal sees the same element. */
struct name {
	struct name *next; /* in the same bucket */
	struct name *after; /* in the tree being published */
	uint32_t id;
	uint32_t hash;
	struct form sent, making;
	int in_tree;
	const struct placed *placed;
	size_t length;
	char key[1];
};

/* What the terminal has said about the protocol. */
enum support { NOT_ASKED, ASKED, SUPPORTED, UNSUPPORTED };

enum scan { TEXT, ESCAPE, CSI, OSC, OSC_ESCAPE };

struct osc508_client {
	int in, out;
	struct osc508_options options;
	char *program;

	enum scan scan;
	struct buffer body; /* parameters and intermediates, or all after ESC ] */
	int too_long;

	enum support support;
	/*
	 * Whether the terminal only seemed to say no, by answering a fence first.
	 */
	int assumed;
	/* How many fences the terminal hasn't answered yet. */
	int unanswered;
	int suspended, closed;
	int wanted;

	size_t chunk, message, nodes;
	/*
	 * The session key as a parameter (":k=1.2.3"), which every sequence has, so
	 * that the terminal can tell the program from text that is only printed
	 * (§6.2). Never log it. Terminals from before draft 0.3.25 have none, and
	 * then it's empty.
	 */
	char key[sizeof ":k=65535.65535.65535"];

	struct name **buckets;
	size_t bucket_count, name_count;
	uint32_t next_id;

	/* Whether the terminal has a tree, and what it knows besides elements. */
	int has_tree;
	/* Whether it may have a tree, even if it needs a full one. */
	int shown;
	struct state {
		uint32_t root, focus;
		int supplement, region_rows;
		int region_cursor; /* from 1, and 0 for the last row */
	} sent;
	uint64_t seq;
	/* The last message's (§3.3). */
	uint32_t group;
	/* How many incremental updates since the last full one. */
	unsigned long since_full;
	int resyncs;
};

struct osc508_client *osc508_new(int in, int out, const struct osc508_options *options)
{
	struct osc508_client *s = calloc(1, sizeof *s);
	const char *name = options->name ? options->name : "";
	if (!s)
		return NULL;
	s->in = in;
	s->out = out;
	s->options = *options;
	s->bucket_count = 256;
	s->buckets = calloc(s->bucket_count, sizeof(struct name *));
	s->program = malloc(strlen(name) + 1);
	if (!s->buckets || !s->program) {
		free(s->buckets);
		free(s->program);
		free(s);
		return NULL;
	}
	strcpy(s->program, name);
	s->options.name = s->program;
	s->chunk = MIN_CHUNK;
	s->message = MIN_MESSAGE;
	s->nodes = MIN_NODES;
	return s;
}

int osc508_supported(const struct osc508_client *s)
{
	return s->support == SUPPORTED ? 1 : s->support == UNSUPPORTED ? 0 : -1;
}

int osc508_wanted(const struct osc508_client *s)
{
	return s->wanted;
}

/* Returns 0 if the terminal can't be written to. */
static int write_all(struct osc508_client *s, const char *data, size_t length)
{
	while (length > 0) {
		ssize_t wrote = write(s->out, data, length);
		if (wrote >= 0) {
			data += wrote;
			length -= (size_t)wrote;
		} else if (errno == EAGAIN || errno == EWOULDBLOCK) {
			fd_set ready;
			if (s->out >= FD_SETSIZE)
				return 0;
			FD_ZERO(&ready);
			FD_SET(s->out, &ready);
			if (select(s->out + 1, NULL, &ready, NULL, NULL) < 0 && errno != EINTR)
				return 0;
		} else if (errno != EINTR) {
			return 0;
		}
	}
	return 1;
}

static void write_string(struct osc508_client *s, const char *text)
{
	(void)write_all(s, text, strlen(text));
}

/* Starts a session. The first mode resets the others, so it goes first (§6.2). */
static void enable(struct osc508_client *s)
{
	if (!s->options.on_action)
		write_string(s, ENABLE);
	else if (!s->options.text_actions)
		write_string(s, ENABLE ENABLE_ACTIONS);
	else
		write_string(s, ENABLE ENABLE_ACTIONS ENABLE_TEXT_ACTIONS);
}

/* Takes the answer to the query, and starts the session if it's yes. */
static void decide(struct osc508_client *s, enum support answer)
{
	s->support = answer;
	if (answer == SUPPORTED && !s->suspended && !s->closed)
		enable(s);
}

void osc508_start(struct osc508_client *s)
{
	if (s->support != NOT_ASKED || s->suspended)
		return;
	s->support = ASKED;
	s->unanswered++;
	write_string(s, QUERY FENCE);
}

/* Messages from the terminal */

/* Whether text starts with a prefix, and if so what comes after it. */
static const char *after(const char *text, const char *prefix)
{
	size_t length = strlen(prefix);
	return strncmp(text, prefix, length) == 0 ? text + length : NULL;
}

/* Reads digits, up to a limit. Returns how many there were, or -1 if too many. */
static int read_digits(const char **text, unsigned long limit, unsigned long *number)
{
	int digits = 0;
	*number = 0;
	for (; **text >= '0' && **text <= '9'; (*text)++) {
		unsigned long digit = (unsigned long)(**text - '0');
		if (*number > (limit - digit) / 10)
			return -1;
		*number = *number * 10 + digit;
		digits++;
	}
	return digits;
}

/* Reads a report on mode 2508, CSI ? 2508 ; status $ y. Returns -1 if it isn't. */
static int mode_report(const char *body, char final)
{
	const char *status = after(body, "?2508;");
	unsigned long number;
	if (final != 'y' || !status || read_digits(&status, INT_MAX, &number) < 1 || strcmp(status, "$") != 0)
		return -1;
	return (int)number;
}

static int is_own(int osc, const char *body, char final)
{
	if (osc)
		return after(body, "508;") != NULL;
	return final == 'y' && (mode_report(body, final) >= 0 || after(body, "?508;"));
}

/* What goes with an action that's sent as text. */
struct action_data {
	char *value;
	int has_num, has_anchor, has_focus;
	double num;
	long anchor, focus;
};

/* A little JSON parser. Each part returns 0 if it isn't valid. */
struct json {
	const char *at, *end;
};

static void skip_space(struct json *j)
{
	while (j->at < j->end && (*j->at == ' ' || *j->at == '\t' || *j->at == '\n' || *j->at == '\r'))
		j->at++;
}

static int take(struct json *j, char c)
{
	skip_space(j);
	if (j->at == j->end || *j->at != c)
		return 0;
	j->at++;
	return 1;
}

static int read_hex(struct json *j, uint32_t *c)
{
	int i;
	*c = 0;
	for (i = 0; i < 4; i++) {
		char h;
		if (j->at == j->end)
			return 0;
		h = *j->at++;
		if (h >= '0' && h <= '9')
			*c = *c << 4 | (uint32_t)(h - '0');
		else if ((h | 0x20) >= 'a' && (h | 0x20) <= 'f')
			*c = *c << 4 | (uint32_t)((h | 0x20) - 'a' + 10);
		else
			return 0;
	}
	return 1;
}

/*
 * Reads a string without its control characters, because nobody could have
 * typed them. The result is for free(), and NULL if the string isn't valid.
 */
static char *read_string(struct json *j, int lines)
{
	struct buffer out = { 0 };
	int valid = 0;
	if (!take(j, '"'))
		return NULL;
	put(&out, "", 0);
	while (j->at < j->end && *j->at != '"') {
		char encoded[4];
		uint32_t c;
		if ((unsigned char)*j->at < 0x20)
			goto done;
		if (*j->at == '\\') {
			static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
			const char *simple;
			if (++j->at == j->end)
				goto done;
			if (*j->at == 'u') {
				uint32_t low;
				j->at++;
				if (!read_hex(j, &c))
					goto done;
				if (c >= 0xdc00 && c < 0xe000)
					goto done; /* half a pair */
				if (c >= 0xd800 && c < 0xdc00) {
					if (j->end - j->at < 6 || j->at[0] != '\\' || j->at[1] != 'u')
						goto done;
					j->at += 2;
					if (!read_hex(j, &low) || low < 0xdc00 || low >= 0xe000)
						goto done;
					c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
				}
			} else {
				simple = memchr(from, *j->at, sizeof from - 1);
				if (!simple)
					goto done;
				c = (uint32_t)to[simple - from];
				j->at++;
			}
		} else {
			/* The payload ends with a 0, so this can't read past it. */
			const unsigned char *at = (const unsigned char *)j->at;
			c = next_character(&at);
			if (c == 0xfffd && (const char *)at - j->at == 1)
				goto done; /* not UTF-8 */
			j->at = (const char *)at;
		}
		if (!is_control(c, lines))
			put(&out, encoded, encode_character(c, encoded));
	}
	valid = take(j, '"') && !out.failed;
done:
	if (!valid)
		buffer_free(&out);
	return out.data;
}

static int read_number(struct json *j, double *number)
{
	/* strtod wants the locale's decimal point, and takes more than JSON does. */
	const char *point = localeconv()->decimal_point;
	const char *start;
	struct buffer text = { 0 };
	char *end = NULL;
	int ok;
	skip_space(j);
	start = j->at;
	if (j->at < j->end && *j->at == '-')
		put(&text, j->at++, 1);
	if (j->at == j->end || *j->at < '0' || *j->at > '9') {
		buffer_free(&text);
		return 0;
	}
	while (j->at < j->end && *j->at && strchr("0123456789.eE+-", *j->at)) {
		if (*j->at == '.')
			puts_to(&text, point);
		else
			put(&text, j->at, 1);
		j->at++;
	}
	*number = text.failed ? 0 : strtod(text.data, &end);
	ok = !text.failed && j->at > start && *end == '\0' && isfinite(*number);
	buffer_free(&text);
	return ok;
}

static int skip_value(struct json *j, int depth)
{
	static const char *const words[] = { "true", "false", "null" };
	double number;
	size_t i;
	skip_space(j);
	if (depth > MAX_DEPTH || j->at == j->end)
		return 0;
	if (*j->at == '"') {
		char *text = read_string(j, 0);
		free(text);
		return text != NULL;
	}
	if (*j->at == '{' || *j->at == '[') {
		char close = *j->at == '{' ? '}' : ']';
		j->at++;
		if (take(j, close))
			return 1;
		do {
			if (close == '}' && (!take(j, '"') || (j->at--, !skip_value(j, depth + 1)) || !take(j, ':')))
				return 0;
			if (!skip_value(j, depth + 1))
				return 0;
		} while (take(j, ','));
		return take(j, close);
	}
	for (i = 0; i < COUNT(words); i++) {
		size_t length = strlen(words[i]);
		if ((size_t)(j->end - j->at) >= length && memcmp(j->at, words[i], length) == 0) {
			j->at += length;
			return 1;
		}
	}
	return read_number(j, &number);
}

/*
 * Reads a whole number from 0, however it's written: 2.0 is one, and 1.5 isn't
 * (§8.6).
 */
static int read_offset(struct json *j, long *offset)
{
	double number;
	if (!read_number(j, &number) || !(number >= 0 && number <= INT_MAX) ||
	    number != (int)number)
		return 0;
	*offset = (long)number;
	return 1;
}

static int read_action_data(struct json *j, int lines, struct action_data *data)
{
	if (!take(j, '{'))
		return 0;
	if (!take(j, '}')) {
		do {
			char *key = read_string(j, 0);
			int ok = key != NULL && take(j, ':');
			if (ok) {
				skip_space(j);
				if (j->end - j->at >= 4 && memcmp(j->at, "null", 4) == 0) {
					j->at += 4;
				} else if (strcmp(key, "value") == 0) {
					free(data->value);
					data->value = read_string(j, lines);
					ok = data->value != NULL;
				} else if (strcmp(key, "num") == 0) {
					ok = data->has_num = read_number(j, &data->num);
				} else if (strcmp(key, "anchor") == 0) {
					ok = data->has_anchor = read_offset(j, &data->anchor);
				} else if (strcmp(key, "focus") == 0) {
					ok = data->has_focus = read_offset(j, &data->focus);
				} else {
					ok = skip_value(j, 0);
				}
			}
			free(key);
			if (!ok)
				return 0;
		} while (take(j, ','));
		if (!take(j, '}'))
			return 0;
	}
	skip_space(j);
	return j->at == j->end;
}

/* Decodes base64, whose padding is optional (§3.1), in place. */
static int decode_base64(char *text, size_t *length)
{
	uint32_t bits = 0;
	int count = 0;
	size_t i, end = strlen(text), out = 0;
	while (end > 0 && text[end - 1] == '=')
		end--;
	if (end % 4 == 1)
		return 0;
	for (i = 0; i < end; i++) {
		char c = text[i];
		uint32_t six;
		if (c >= 'A' && c <= 'Z')
			six = (uint32_t)(c - 'A');
		else if (c >= 'a' && c <= 'z')
			six = (uint32_t)(c - 'a' + 26);
		else if (c >= '0' && c <= '9')
			six = (uint32_t)(c - '0' + 52);
		else if (c == '+' || c == '/')
			six = c == '+' ? 62 : 63;
		else
			return 0;
		bits = bits << 6 | six;
		count += 6;
		if (count >= 8) {
			count -= 8;
			text[out++] = (char)(bits >> count & 0xff);
		}
	}
	text[out] = '\0';
	*length = out;
	return 1;
}

/*
 * The element with an id, if it's in the terminal's tree. Actions are rare
 * enough to look through them all.
 */
static struct name *find_id(struct osc508_client *s, uint32_t id)
{
	size_t i;
	struct name *name;
	if (!s->has_tree)
		return NULL;
	for (i = 0; i < s->bucket_count; i++)
		for (name = s->buckets[i]; name; name = name->next)
			if (name->id == id && name->sent.json)
				return name;
	return NULL;
}

/*
 * Passes on an action if the element listed it. Terminals aren't meant to send
 * others.
 */
static void act(struct osc508_client *s, const struct name *name, struct osc508_action *action)
{
	char *key;
	if (!s->options.on_action || !name || !(name->sent.actions & action->name))
		return;
	if (action->name == OSC508_ACTION_CUSTOM) {
		int i;
		for (i = 0; i < name->sent.custom_count; i++)
			if (name->sent.custom[i] == action->custom_id)
				break;
		if (i == name->sent.custom_count)
			return;
	}
	/* The program may publish a tree without this element before it's done. */
	key = malloc(name->length + 1);
	if (!key)
		return;
	memcpy(key, name->key, name->length + 1);
	action->key = key;
	s->options.on_action(s->options.user, action);
	free(key);
}

/*
 * t=action:node=2:do=set_value ; payload. It has to come in one piece, as every
 * known terminal sends it.
 */
static void receive_text_action(struct osc508_client *s, char *params)
{
	char *payload = strchr(params, ';');
	char *pair, *next;
	unsigned long id = 0;
	int is_action = 0;
	/* Whether this is the first chunk and the last, and so all of them (§3.3). */
	int first = 1, last = 1;
	struct osc508_action action = { 0 };
	struct action_data data = { 0 };
	struct name *name;
	struct json j;
	size_t length;
	if (!payload)
		return;
	*payload++ = '\0';
	for (pair = params; pair; pair = next) {
		const char *value;
		next = strchr(pair, ':');
		if (next)
			*next++ = '\0';
		if ((value = after(pair, "t="))) {
			is_action = strcmp(value, "action") == 0;
		} else if ((value = after(pair, "do="))) {
			action.name = strcmp(value, "set_value") == 0 ? OSC508_ACTION_SET_VALUE :
				      strcmp(value, "set_selection") == 0 ? OSC508_ACTION_SET_SELECTION : 0;
		} else if ((value = after(pair, "node="))) {
			if (read_digits(&value, 0xffffffffUL, &id) < 1 || *value)
				id = 0;
		} else if ((value = after(pair, "n="))) {
			first = strcmp(value, "0") == 0;
		} else if ((value = after(pair, "m="))) {
			last = strcmp(value, "1") != 0;
		}
	}
	name = id ? find_id(s, (uint32_t)id) : NULL;
	if (!is_action || !first || !last || !action.name || !name || !decode_base64(payload, &length))
		return;
	j.at = payload;
	j.end = payload + length;
	if (read_action_data(&j, name->sent.lines, &data)) {
		action.value = data.value;
		action.num = data.num;
		action.anchor = data.anchor;
		action.caret = data.focus;
		if (action.name == OSC508_ACTION_SET_VALUE ? data.value || data.has_num : data.has_anchor && data.has_focus)
			act(s, name, &action);
	}
	free(data.value);
}

static size_t at_least(unsigned long number, unsigned long unit, size_t minimum)
{
	return number > minimum / unit ? (size_t)(number * unit) : minimum;
}

/* CSI ? 508 ; kind ; ... y (§5, §9.3) */
static void receive_numbers(struct osc508_client *s, const char *body)
{
	unsigned long p[10] = { 0 };
	size_t count = 0;
	for (;;) {
		unsigned long number;
		if (read_digits(&body, INT_MAX, &number) < 0) /* an empty one is 0 */
			return;
		if (count < COUNT(p))
			p[count++] = number;
		if (*body == '\0')
			break;
		if (*body++ != ';')
			return;
	}
	if (p[0] == 1 && count >= 6) {
		s->chunk = at_least(p[2], 1024, MIN_CHUNK);
		s->message = at_least(p[3], 1024, MIN_MESSAGE);
		s->nodes = at_least(p[4], 1, MIN_NODES);
		/* Numbers that aren't there are 0, which no part of a key is. */
		s->key[0] = '\0';
		if (p[6] >= 1 && p[6] <= 0xffff && p[7] >= 1 && p[7] <= 0xffff && p[8] >= 1 && p[8] <= 0xffff)
			snprintf(s->key, sizeof s->key, ":k=%lu.%lu.%lu", p[6], p[7], p[8]);
	} else if (p[0] == 2) {
		/*
		 * Only a terminal that rejected an incremental update counts against
		 * them, not a consumer attaching (§8.4).
		 */
		if (count > 1 && p[1] == 1 && s->wanted && s->since_full > 0)
			s->resyncs++;
		s->since_full = 0; /* it can ask again about the same one, which counts once */
		s->has_tree = 0;
		s->wanted = 1;
		if (s->options.on_demand)
			s->options.on_demand(s->options.user);
	} else if (p[0] == 3) {
		s->wanted = 0;
		s->has_tree = 0;
	} else if (p[0] == 4 && count >= 4 && p[1] <= 0xffff && p[2] <= 0xffff && p[1] + p[2] > 0 &&
		   p[3] >= 1 && p[3] <= NUMERIC_ACTIONS) {
		struct osc508_action action = { 0 };
		action.name = 1u << (p[3] - 1);
		if (action.name == OSC508_ACTION_CUSTOM)
			action.custom_id = (int)p[4];
		act(s, find_id(s, (uint32_t)(p[1] << 16 | p[2])), &action);
	}
}

/* Handles a sequence from the terminal. */
static void receive(struct osc508_client *s, int osc, char *body, char final)
{
	int status;
	if (!osc && final == 'c' && body[0] == '?') {
		if (s->unanswered > 0)
			s->unanswered--;
		if (s->support == ASKED) {
			s->assumed = 1;
			decide(s, UNSUPPORTED);
		}
		return;
	}
	status = osc ? -1 : mode_report(body, final);
	if (status >= 0) {
		int supported = status == 1 || status == 2;
		if (supported && s->support == UNSUPPORTED && s->assumed) {
			/*
			 * The answer that seemed to mean no was to someone else's question,
			 * so the one to this session's is still to come.
			 */
			s->support = ASKED;
			s->unanswered++;
		}
		s->assumed = 0;
		if (s->support == ASKED)
			decide(s, supported ? SUPPORTED : UNSUPPORTED);
		return;
	}
	if (s->support != SUPPORTED || s->closed || s->suspended || !is_own(osc, body, final))
		return;
	if (osc)
		receive_text_action(s, body + strlen("508;"));
	else
		receive_numbers(s, body + strlen("?508;"));
}

/* Handles the byte after an ESC. */
static void begin(struct osc508_client *s, char c)
{
	s->body.length = 0;
	s->too_long = 0;
	s->scan = c == '[' ? CSI : c == ']' ? OSC : c == '\033' ? ESCAPE : TEXT;
}

enum osc508_input osc508_feed(struct osc508_client *s, const char *input, size_t length)
{
	size_t i, covered = 0;
	/* Where the sequence began. One from an earlier call began before the first. */
	size_t start = 0, escape = 0;
	for (i = 0; i < length; i++) {
		char c = input[i];
		int finished = 0, osc = 0;
		if (c == '\033')
			escape = i;
		switch (s->scan) {
		case TEXT:
			if (c == '\033')
				s->scan = ESCAPE;
			break;
		case ESCAPE:
			start = escape;
			begin(s, c);
			break;
		case CSI:
			if (c == '\033')
				s->scan = ESCAPE;
			else if (c >= 0x20 && c <= 0x3f)
				put(&s->body, &c, 1);
			else if (c >= 0x40 && c <= 0x7e)
				finished = 1;
			else
				s->scan = TEXT;
			break;
		case OSC:
			if (c == '\033')
				s->scan = OSC_ESCAPE;
			else if (c == '\007')
				finished = osc = 1;
			else if (c == '\0' || s->body.length >= MAX_INBOUND)
				s->too_long = 1;
			else
				put(&s->body, &c, 1);
			break;
		case OSC_ESCAPE:
			if (c == '\\') {
				finished = osc = 1;
			} else {
				start = escape;
				begin(s, c);
			}
			break;
		}
		if (s->scan == CSI && s->body.length >= MAX_INBOUND) {
			s->too_long = 1;
			s->body.length = 0;
		}
		if (finished) {
			s->scan = TEXT;
			put(&s->body, "", 0); /* so that there's always a string */
			if (s->body.failed) {
				buffer_free(&s->body);
			} else if (!s->too_long) {
				char final = osc ? '\0' : c;
				if (start == covered && is_own(osc, s->body.data, final))
					covered = i + 1;
				receive(s, osc, s->body.data, final);
			}
		}
	}
	if (s->scan != TEXT)
		return OSC508_INPUT_PARTIAL;
	return length > 0 && covered == length ? OSC508_INPUT_MESSAGE : OSC508_INPUT_OTHER;
}

/* Publishing */

static uint32_t hash_key(const char *key)
{
	uint32_t hash = 2166136261u; /* FNV-1a */
	for (; *key; key++)
		hash = (hash ^ (unsigned char)*key) * 16777619u;
	return hash;
}

static struct name *find_key(const struct osc508_client *s, const char *key)
{
	uint32_t hash = hash_key(key);
	struct name *name;
	for (name = s->buckets[hash % s->bucket_count]; name; name = name->next)
		if (name->hash == hash && strcmp(name->key, key) == 0)
			return name;
	return NULL;
}

/* An element of the tree being published. */
static struct name *find_in_tree(const struct osc508_client *s, const char *key)
{
	struct name *name = key ? find_key(s, key) : NULL;
	return name && name->in_tree ? name : NULL;
}

/* The name for a key, which is made if there isn't one. NULL without memory. */
static struct name *intern(struct osc508_client *s, const char *key)
{
	struct name *name = find_key(s, key);
	size_t length = strlen(key);
	if (name)
		return name;
	if (s->name_count >= s->bucket_count) {
		size_t count = s->bucket_count * 2, i;
		struct name **buckets = calloc(count, sizeof *buckets);
		if (buckets) { /* without memory, it's only slower */
			for (i = 0; i < s->bucket_count; i++) {
				struct name *next;
				for (name = s->buckets[i]; name; name = next) {
					next = name->next;
					name->next = buckets[name->hash % count];
					buckets[name->hash % count] = name;
				}
			}
			free(s->buckets);
			s->buckets = buckets;
			s->bucket_count = count;
		}
	}
	name = calloc(1, sizeof *name + length);
	if (!name)
		return NULL;
	memcpy(name->key, key, length + 1);
	name->length = length;
	name->hash = hash_key(key);
	name->id = ++s->next_id; /* a program would have to run for years to use them up */
	name->next = s->buckets[name->hash % s->bucket_count];
	s->buckets[name->hash % s->bucket_count] = name;
	s->name_count++;
	return name;
}

static void free_name(struct name *name)
{
	free(name->sent.json);
	free(name->making.json);
	free(name);
}

/*
 * Drops the names of elements that aren't in the tree, once there are many of
 * them, so scrolling through a long history doesn't keep every row of it.
 */
static void forget(struct osc508_client *s, size_t nodes)
{
	size_t i;
	if (s->name_count < 4096 + 4 * nodes)
		return;
	for (i = 0; i < s->bucket_count; i++) {
		struct name **link = &s->buckets[i];
		while (*link) {
			struct name *name = *link;
			if (name->sent.json) {
				link = &name->next;
			} else {
				*link = name->next;
				free_name(name);
				s->name_count--;
			}
		}
	}
}

/* The elements being published, in order. */
struct placing {
	struct name *first, *last;
	size_t count;
};

/* Gives an element and everything in it a name. */
static enum osc508_error place(struct osc508_client *s, struct placing *all, const struct placed *p,
			       const char *parent, size_t index, int depth)
{
	struct name *name = NULL;
	const struct placed *child;
	size_t i = 0;
	if (depth > MAX_DEPTH)
		return OSC508_ERR_TOO_DEEP;
	if (p->children > MAX_CHILDREN)
		return OSC508_ERR_TOO_MANY_CHILDREN;
	if (all->count >= s->nodes)
		return OSC508_ERR_TOO_MANY_NODES;
	if (p->key && *p->key) {
		name = intern(s, p->key);
		if (!name)
			return OSC508_ERR_MEMORY;
	}
	if (!name || name->in_tree) {
		/*
		 * It's named after its place, with a control character so that the
		 * program's own keys don't clash with it.
		 */
		struct buffer key = { 0 };
		puts_to(&key, parent);
		puts_to(&key, "\001");
		put_integer(&key, (unsigned long)index);
		do {
			name = key.failed ? NULL : intern(s, key.data);
			puts_to(&key, "\001");
		} while (name && name->in_tree);
		buffer_free(&key);
		if (!name)
			return OSC508_ERR_MEMORY;
	}
	name->in_tree = 1;
	name->placed = p;
	name->after = NULL;
	if (all->last)
		all->last->after = name;
	else
		all->first = name;
	all->last = name;
	all->count++;
	for (child = p->first; child; child = child->next) {
		enum osc508_error error = place(s, all, child, name->key, i++, depth + 1);
		if (error)
			return error;
	}
	return OSC508_OK;
}

static void put_field(struct buffer *b, const char *name)
{
	puts_to(b, ",\"");
	puts_to(b, name);
	puts_to(b, "\":");
}

static void put_text_field(struct buffer *b, const char *name, const char *text)
{
	if (text && *text) {
		put_field(b, name);
		put_text(b, text, MAX_TEXT, 0);
	}
}

static void put_count(struct buffer *b, const char *name, long count)
{
	if (count > 0) {
		put_field(b, name);
		put_integer(b, (unsigned long)count);
	}
}

static void put_flag(struct buffer *b, const char *name, int flag)
{
	if (flag) {
		put_field(b, name);
		puts_to(b, "true");
	}
}

static void put_state(struct buffer *b, const char *name, enum osc508_state state)
{
	if (state != OSC508_UNSET) {
		put_field(b, name);
		puts_to(b, state == OSC508_TRUE ? "true" : state == OSC508_MIXED ? "\"mixed\"" : "false");
	}
}

static void put_real(struct buffer *b, const char *name, double number)
{
	if (isfinite(number)) {
		put_field(b, name);
		put_number(b, number);
	}
}

/* Writes the ids of the elements with these keys, leaving out unknown ones. */
static void put_related(const struct osc508_client *s, struct buffer *b, const char *name, const char *const keys[4])
{
	int i, any = 0;
	for (i = 0; i < 4; i++) {
		const struct name *related = find_in_tree(s, keys[i]);
		if (!related)
			continue;
		if (any)
			puts_to(b, ",");
		else {
			put_field(b, name);
			puts_to(b, "[");
		}
		any = 1;
		put_integer(b, related->id);
	}
	if (any)
		puts_to(b, "]");
}

static void put_children(struct buffer *b, const struct name *name)
{
	const struct placed *child;
	const struct name *at = name->after;
	int any = 0;
	/*
	 * Elements are in reading order, so each child comes after the one before
	 * it and everything in that.
	 */
	for (child = name->placed->first; child; child = child->next) {
		while (at->placed != child)
			at = at->after;
		if (any)
			puts_to(b, ",");
		else
			put_field(b, "children"), puts_to(b, "[");
		any = 1;
		put_integer(b, at->id);
	}
	if (any)
		puts_to(b, "]");
}

static long clamp(long number, long low, long high)
{
	return number < low ? low : number > high ? high : number;
}

/* Whether terminals take a custom action (§9.2). */
static int is_sendable(const struct osc508_custom_action *custom)
{
	return custom->id >= 1 && custom->id <= 65535 && custom->label;
}

/*
 * Writes an element as it goes to the terminal (§7.3), making it fit the limits
 * (§13) and the rules on text (§12.1).
 */
static enum osc508_error make_form(const struct osc508_client *s, struct name *name)
{
	const struct osc508_element *e = &name->placed->element;
	struct form *form = &name->making;
	struct buffer b = { 0 };
	const struct name *active;
	size_t i;

	form->actions = e->actions & ~(unsigned)OSC508_ACTION_CUSTOM;
	form->lines = has_lines(e);
	form->custom_count = 0;

	puts_to(&b, "{\"id\":");
	put_integer(&b, name->id);
	put_field(&b, "role");
	puts_to(&b, "\"");
	puts_to(&b, role_name(e->role));
	puts_to(&b, "\"");
	put_text_field(&b, "label", e->label);
	if (!e->secret) { /* or its value, or how long it is, would get out (§12.3) */
		const char *value = e->value ? e->value : "";
		long length = 0;
		if (has_value(e)) {
			put_field(&b, "value");
			length = put_text(&b, value, MAX_VALUE, form->lines);
		}
		if (e->priv.has & HAS_SELECTION) {
			put_field(&b, "selection");
			puts_to(&b, "{\"anchor\":");
			put_integer(&b, (unsigned long)clamp(e->priv.anchor, 0, length));
			puts_to(&b, ",\"focus\":");
			put_integer(&b, (unsigned long)clamp(e->priv.caret, 0, length));
			puts_to(&b, "}");
		}
	}
	put_text_field(&b, "description", e->description);
	put_text_field(&b, "placeholder", e->placeholder);
	put_text_field(&b, "lang", e->lang);
	put_children(&b, name);

	for (i = 0; i < e->custom_action_count && form->custom_count < MAX_CUSTOM_ACTIONS; i++) {
		const struct osc508_custom_action *custom = &e->custom_actions[i];
		if (!is_sendable(custom))
			continue;
		if (form->custom_count == 0)
			put_field(&b, "custom_actions"), puts_to(&b, "[");
		else
			puts_to(&b, ",");
		puts_to(&b, "{\"id\":");
		put_integer(&b, (unsigned long)custom->id);
		put_field(&b, "label");
		put_text(&b, custom->label, MAX_TEXT, 0);
		puts_to(&b, "}");
		form->custom[form->custom_count++] = custom->id;
		form->actions |= OSC508_ACTION_CUSTOM;
	}
	if (form->custom_count > 0)
		puts_to(&b, "]");
	if (form->actions & ~(unsigned)OSC508_ACTION_CUSTOM) { /* custom_actions says that (§9.1) */
		int any = 0;
		put_field(&b, "actions");
		puts_to(&b, "[");
		for (i = 0; i < COUNT(action_names); i++) {
			if (!(form->actions & 1u << i) || 1u << i == OSC508_ACTION_CUSTOM)
				continue;
			puts_to(&b, any ? ",\"" : "\"");
			puts_to(&b, action_names[i]);
			puts_to(&b, "\"");
			any = 1;
		}
		puts_to(&b, "]");
	}

	put_state(&b, "selected", e->selected);
	put_state(&b, "checked", e->checked);
	put_state(&b, "expanded", e->expanded);
	put_state(&b, "pressed", e->pressed);
	put_text_field(&b, "has_popup", popup_name(e->has_popup));
	put_text_field(&b, "orientation", orientation_name(e->orientation));
	put_flag(&b, "busy", e->busy);
	put_flag(&b, "disabled", e->disabled);
	put_flag(&b, "required", e->required);
	put_flag(&b, "invalid", e->invalid);
	put_flag(&b, "secret", e->secret);
	put_flag(&b, "multiline", e->multiline);
	put_flag(&b, "multiselectable", e->multiselectable);
	put_flag(&b, "readonly", e->readonly);
	if (e->priv.has & HAS_NUMBER) {
		put_real(&b, "num", e->priv.num);
		put_real(&b, "min", e->priv.min);
		put_real(&b, "max", e->priv.max);
	}
	if (e->priv.has & HAS_STEP)
		put_real(&b, "step", e->priv.step);
	put_count(&b, "pos", e->pos);
	put_count(&b, "size", e->size);
	put_count(&b, "level", e->level);
	put_count(&b, "rows", e->rows);
	put_count(&b, "cols", e->cols);
	if ((e->priv.has & HAS_CELL) && e->priv.row >= 0) {
		put_field(&b, "row");
		put_integer(&b, (unsigned long)e->priv.row);
	}
	if ((e->priv.has & HAS_CELL) && e->priv.col >= 0) {
		put_field(&b, "col");
		put_integer(&b, (unsigned long)e->priv.col);
	}
	if (e->live > OSC508_LIVE_UNSET && (size_t)e->live < COUNT(live_names)) {
		put_field(&b, "live");
		puts_to(&b, "\"");
		puts_to(&b, live_names[e->live]);
		puts_to(&b, "\"");
	}
	put_related(s, &b, "labelled_by", e->labelled_by);
	put_related(s, &b, "described_by", e->described_by);
	put_related(s, &b, "controls", e->controls);
	active = find_in_tree(s, e->active_descendant);
	if (active) {
		put_field(&b, "active_descendant");
		put_integer(&b, active->id);
	}
	if (e->priv.has & HAS_BOUNDS) {
		/* Without the part above or to the left of the screen (§7.5). */
		long col = clamp(e->priv.bounds[0], 0, MAX_CELLS), row = clamp(e->priv.bounds[1], 0, MAX_CELLS);
		char text[80];
		snprintf(text, sizeof text, "[%ld,%ld,%ld,%ld]", col, row,
			 clamp((long)e->priv.bounds[0] + e->priv.bounds[2] - col, 0, MAX_CELLS),
			 clamp((long)e->priv.bounds[1] + e->priv.bounds[3] - row, 0, MAX_CELLS));
		put_field(&b, "bounds");
		puts_to(&b, text);
	}
	puts_to(&b, "}");

	if (b.failed) {
		buffer_free(&b);
		return OSC508_ERR_MEMORY;
	}
	form->json = b.data;
	form->length = b.length;
	return OSC508_OK;
}

/*
 * Writes a message as escape sequences no longer than the terminal takes
 * (§3.3), all at once.
 */
static enum osc508_error send_message(struct osc508_client *s, const char *type, const struct buffer *json)
{
	static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const size_t frame = strlen("\033]508;;\033\\");
	struct buffer payload = { 0 }, out = { 0 };
	size_t i, at;
	enum osc508_error error = OSC508_OK;
	char params[64];
	if (json->failed)
		return OSC508_ERR_MEMORY;
	snprintf(params, sizeof params, "%s%s", type, s->key);
	for (i = 0; i < json->length; i += 3) {
		const unsigned char *d = (const unsigned char *)json->data + i;
		size_t left = json->length - i;
		uint32_t bits = (uint32_t)d[0] << 16 | (left > 1 ? (uint32_t)d[1] << 8 : 0) | (left > 2 ? d[2] : 0);
		char four[4];
		four[0] = digits[bits >> 18];
		four[1] = digits[bits >> 12 & 63];
		four[2] = digits[bits >> 6 & 63];
		four[3] = digits[bits & 63];
		put(&payload, four, left > 2 ? 4 : left + 1);
	}
	s->group = (s->group + 1) & 0x7fffffff;
	if (frame + strlen(params) + payload.length <= s->chunk) {
		puts_to(&out, "\033]508;");
		puts_to(&out, params);
		puts_to(&out, ";");
		put(&out, payload.data, payload.length);
		puts_to(&out, "\033\\");
	} else {
		/* Room for the group and index, at their longest. */
		size_t room = s->chunk - frame - strlen(params) - strlen(":i=2147483647:n=4294967295:m=1");
		unsigned long n = 0;
		for (at = 0; at < payload.length; at += room, n++) {
			size_t left = payload.length - at;
			char chunk[48];
			snprintf(chunk, sizeof chunk, ":i=%lu:n=%lu%s;", (unsigned long)s->group, n,
				 left > room ? ":m=1" : "");
			puts_to(&out, "\033]508;");
			puts_to(&out, params);
			puts_to(&out, chunk);
			put(&out, payload.data + at, left > room ? room : left);
			puts_to(&out, "\033\\");
		}
	}
	if (payload.failed || out.failed)
		error = OSC508_ERR_MEMORY;
	else if (!write_all(s, out.data, out.length))
		error = OSC508_ERR_WRITE;
	buffer_free(&payload);
	buffer_free(&out);
	return error;
}

/* Sends the elements that have a form, if they differ from what was sent. */
static enum osc508_error send_update(struct osc508_client *s, const struct placing *all, const struct state *state)
{
	const struct state *old = &s->sent;
	const struct name *name;
	struct buffer b = { 0 };
	size_t changed = 0;
	int full, any = 0;
	enum osc508_error error;

	for (name = all->first; name; name = name->after)
		if (!name->sent.json || name->sent.length != name->making.length ||
		    memcmp(name->sent.json, name->making.json, name->making.length) != 0)
			changed++;
	if (s->has_tree && !changed && state->root == old->root && state->focus == old->focus &&
	    state->supplement == old->supplement && state->region_rows == old->region_rows &&
	    state->region_cursor == old->region_cursor)
		return OSC508_OK;
	full = !s->has_tree || s->resyncs >= RESYNCS_BEFORE_FULL || changed >= all->count;

	{
		char seq[32];
		snprintf(seq, sizeof seq, "{\"seq\":%llu", (unsigned long long)s->seq + 1);
		puts_to(&b, seq);
	}
	if (full) {
		put_field(&b, "full");
		puts_to(&b, "true");
		put_field(&b, "name");
		put_text(&b, s->options.name, MAX_TEXT, 0);
	}
	if (full || state->root != old->root) {
		put_field(&b, "root");
		put_integer(&b, state->root);
	}
	if (full || state->focus != old->focus) {
		put_field(&b, "focus");
		put_integer(&b, state->focus);
	}
	if (full || state->supplement != old->supplement) {
		put_field(&b, "presentation");
		puts_to(&b, state->supplement ? "\"supplement\"" : "\"replace\"");
	}
	if (full || state->region_rows != old->region_rows || state->region_cursor != old->region_cursor) {
		put_field(&b, "region");
		if (state->region_rows > 0) {
			puts_to(&b, "{\"rows\":");
			put_integer(&b, (unsigned long)state->region_rows);
			if (state->region_cursor > 0) {
				put_field(&b, "cursor");
				put_integer(&b, (unsigned long)state->region_cursor - 1);
			}
			puts_to(&b, "}");
		} else {
			puts_to(&b, "null");
		}
	}
	/* Elements that have gone are left for the terminal to notice (§8.3). */
	for (name = all->first; name; name = name->after) {
		if (!full && name->sent.json && name->sent.length == name->making.length &&
		    memcmp(name->sent.json, name->making.json, name->making.length) == 0)
			continue;
		if (any)
			puts_to(&b, ",");
		else
			put_field(&b, "nodes"), puts_to(&b, "[");
		any = 1;
		put(&b, name->making.json, name->making.length);
	}
	puts_to(&b, any ? "]}" : "}");

	if (b.failed)
		error = OSC508_ERR_MEMORY;
	else if (b.length > s->message)
		error = OSC508_ERR_TOO_LARGE;
	else
		error = send_message(s, full ? "t=update:f=1" : "t=update", &b);
	buffer_free(&b);
	if (error)
		return error;
	s->seq++;
	s->since_full = full ? 0 : s->since_full + 1;
	return OSC508_OK;
}

enum osc508_error osc508_publish(struct osc508_client *s, const struct osc508_tree *tree)
{
	struct placing all = { 0 };
	struct state state = { 0 };
	struct name *name;
	enum osc508_error error;
	size_t i;
	if (!s->wanted)
		return OSC508_OK;
	if (!tree || tree->arena->failed)
		return OSC508_ERR_MEMORY;
	if (!tree->arena->root)
		return OSC508_ERR_NO_ROOT;

	/* Names first, because relationships can point forwards. */
	error = place(s, &all, tree->arena->root, "", 0, 1);
	for (name = all.first; name && !error; name = name->after)
		error = make_form(s, name);
	if (!error) {
		struct name *focus = find_in_tree(s, tree->focus);
		state.root = all.first->id;
		state.focus = focus ? focus->id : state.root;
		state.supplement = tree->presentation == OSC508_PRESENTATION_SUPPLEMENT;
		/* More rows than a terminal can have is no region, like none (§8.6). */
		if (tree->region_rows > 0 && tree->region_rows <= MAX_CELLS)
			state.region_rows = tree->region_rows;
		/* One outside the region is on the last row (§8.6). */
		if (tree->region_cursor >= 0 && tree->region_cursor < state.region_rows)
			state.region_cursor = tree->region_cursor + 1;
		if (!s->has_tree) {
			/* The terminal has nothing, so there's nothing to compare with. */
			for (i = 0; i < s->bucket_count; i++) {
				for (name = s->buckets[i]; name; name = name->next) {
					free(name->sent.json);
					name->sent.json = NULL;
				}
			}
		}
		error = send_update(s, &all, &state);
	}
	if (error) {
		for (name = all.first; name; name = name->after) {
			free(name->making.json);
			name->making.json = NULL;
			name->in_tree = 0;
		}
		return error;
	}
	/* What was made is now what the terminal has. */
	for (i = 0; i < s->bucket_count; i++) {
		for (name = s->buckets[i]; name; name = name->next) {
			free(name->sent.json);
			name->sent = name->making; /* nothing, if it isn't in the tree */
			memset(&name->making, 0, sizeof name->making);
			name->in_tree = 0;
			name->placed = NULL;
		}
	}
	s->has_tree = 1;
	s->shown = 1;
	s->sent = state;
	forget(s, all.count);
	return OSC508_OK;
}

enum osc508_error osc508_clear(struct osc508_client *s)
{
	char clear[64];
	if (!s->wanted || !s->shown)
		return OSC508_OK;
	snprintf(clear, sizeof clear, "\033]508;t=clear%s\033\\", s->key);
	if (!write_all(s, clear, strlen(clear)))
		return OSC508_ERR_WRITE;
	s->has_tree = 0;
	s->shown = 0;
	s->since_full = 0;
	return OSC508_OK;
}

enum osc508_error osc508_announce(struct osc508_client *s, const char *text, enum osc508_priority priority)
{
	struct buffer b = { 0 };
	enum osc508_error error;
	if (!s->wanted)
		return OSC508_OK;
	puts_to(&b, "{\"text\":");
	put_text(&b, text, MAX_TEXT, 0);
	put_field(&b, "priority");
	puts_to(&b, priority == OSC508_PRIORITY_ASSERTIVE ? "\"assertive\"}" : "\"polite\"}");
	error = send_message(s, "t=announce", &b);
	buffer_free(&b);
	return error;
}

/* Ending */

static long milliseconds_since(const struct timeval *start)
{
	struct timeval now;
	gettimeofday(&now, NULL);
	return (long)(now.tv_sec - start->tv_sec) * 1000 + (long)(now.tv_usec - start->tv_usec) / 1000;
}

/*
 * Reads until the terminal has answered every fence, and so has sent everything
 * it's going to send, so that none of it reaches whatever reads the terminal
 * next (§6.6).
 */
static void drain(struct osc508_client *s)
{
	struct timeval start;
	gettimeofday(&start, NULL);
	while (s->unanswered > 0 && s->in >= 0 && s->in < FD_SETSIZE) {
		long elapsed = milliseconds_since(&start), left = DRAIN_TIMEOUT - elapsed;
		struct timeval timeout;
		fd_set ready;
		char input[256];
		ssize_t length;
		int count;
		if (left <= 0 || elapsed < 0) /* the clock can be set back */
			break;
		timeout.tv_sec = left / 1000;
		timeout.tv_usec = (left % 1000) * 1000;
		FD_ZERO(&ready);
		FD_SET(s->in, &ready);
		count = select(s->in + 1, &ready, NULL, NULL, &timeout);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			break;
		length = read(s->in, input, sizeof input);
		if (length < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (length <= 0)
			break;
		osc508_feed(s, input, (size_t)length);
	}
	s->unanswered = 0;
}

/* Resets the mode, and forgets the session, because the terminal does too. */
static void end(struct osc508_client *s)
{
	if (s->support == SUPPORTED) {
		s->unanswered++;
		write_string(s, DISABLE FENCE);
	}
	s->wanted = 0;
	s->has_tree = 0;
	s->shown = 0;
	s->since_full = 0;
	s->resyncs = 0;
	s->chunk = MIN_CHUNK;
	s->message = MIN_MESSAGE;
	s->nodes = MIN_NODES;
	s->key[0] = '\0';
}

void osc508_suspend(struct osc508_client *s)
{
	if (s->suspended)
		return;
	s->suspended = 1;
	end(s);
	drain(s);
}

void osc508_resume(struct osc508_client *s)
{
	if (!s->suspended)
		return;
	s->suspended = 0;
	if (s->support == SUPPORTED)
		enable(s);
}

void osc508_close(struct osc508_client *s)
{
	size_t i;
	if (!s)
		return;
	s->closed = 1;
	if (!s->suspended) {
		end(s);
		drain(s);
	}
	for (i = 0; i < s->bucket_count; i++) {
		struct name *name, *next;
		for (name = s->buckets[i]; name; name = next) {
			next = name->next;
			free_name(name);
		}
	}
	free(s->buckets);
	free(s->program);
	buffer_free(&s->body);
	free(s);
}

const char *osc508_strerror(enum osc508_error error)
{
	switch (error) {
	case OSC508_OK:
		return "no error";
	case OSC508_ERR_NO_ROOT:
		return "the tree has no root";
	case OSC508_ERR_TOO_DEEP:
		return "the tree is more than 64 levels deep";
	case OSC508_ERR_TOO_MANY_NODES:
		return "the tree has more nodes than the terminal takes";
	case OSC508_ERR_TOO_MANY_CHILDREN:
		return "an element has more than 2000 children";
	case OSC508_ERR_TOO_LARGE:
		return "the update is larger than the terminal takes";
	case OSC508_ERR_MEMORY:
		return "out of memory";
	case OSC508_ERR_WRITE:
		return "the terminal can't be written to";
	}
	return "unknown error";
}

/* Testing */

static void put_word(struct buffer *b, const char *word)
{
	puts_to(b, " ");
	puts_to(b, word);
}

static void put_quoted(struct buffer *b, const char *before, const char *text)
{
	if (text && *text) {
		put_word(b, before);
		put_text(b, text, MAX_TEXT, 0);
	}
}

static void put_checked(struct buffer *b, const char *before, enum osc508_state state)
{
	if (state != OSC508_UNSET) {
		put_word(b, before);
		puts_to(b, state == OSC508_TRUE ? "true" : state == OSC508_MIXED ? "mixed" : "false");
	}
}

static void put_format(struct buffer *b, const struct osc508_tree *tree, const struct placed *p, int depth)
{
	const struct osc508_element *e = &p->element;
	const struct placed *child;
	int i, any = 0, custom_count = 0;
	long length = 0;
	size_t n;
	for (i = 0; i < depth; i++)
		puts_to(b, "  ");
	puts_to(b, role_name(e->role));
	put_quoted(b, "", e->label);
	if (e->secret ? e->value && *e->value : has_value(e)) {
		put_word(b, "value=");
		length = put_text(b, e->value && !e->secret ? e->value : "", MAX_VALUE, has_lines(e));
	}
	put_quoted(b, "placeholder=", e->placeholder);
	if (e->description && *e->description) {
		put_word(b, "(");
		put_clean(b, e->description, MAX_TEXT, 0, 0);
		puts_to(b, ")");
	}
	if (e->selected == OSC508_TRUE)
		put_word(b, "selected");
	put_checked(b, "checked=", e->checked);
	put_checked(b, "pressed=", e->pressed);
	if (e->expanded != OSC508_UNSET)
		put_word(b, e->expanded == OSC508_TRUE ? "expanded" : "collapsed");
	if (popup_name(e->has_popup)) {
		put_word(b, "has_popup=");
		puts_to(b, popup_name(e->has_popup));
	}
	if (orientation_name(e->orientation)) {
		put_word(b, "orientation=");
		puts_to(b, orientation_name(e->orientation));
	}
	if (e->busy)
		put_word(b, "busy");
	if (e->disabled)
		put_word(b, "disabled");
	if (e->required)
		put_word(b, "required");
	if (e->invalid)
		put_word(b, "invalid");
	if (e->secret)
		put_word(b, "secret");
	if (e->multiselectable)
		put_word(b, "multiselectable");
	if (e->readonly)
		put_word(b, "readonly");
	if (e->level > 0) {
		put_word(b, "level=");
		put_integer(b, (unsigned long)e->level);
	}
	if ((e->priv.has & HAS_NUMBER) && isfinite(e->priv.num)) {
		put_word(b, "num=");
		put_number(b, e->priv.num);
	}
	if (e->pos > 0) {
		put_word(b, "");
		put_integer(b, (unsigned long)e->pos);
		puts_to(b, "/");
		if (e->size > 0)
			put_integer(b, (unsigned long)e->size);
		else
			puts_to(b, "?");
	}
	if ((e->priv.has & HAS_SELECTION) && !e->secret) {
		put_word(b, "caret=");
		put_integer(b, (unsigned long)clamp(e->priv.caret, 0, length));
	}
	for (i = 0; i < (int)COUNT(action_names); i++) {
		if (!(e->actions & 1u << i) || (1 << i) == OSC508_ACTION_CUSTOM)
			continue;
		puts_to(b, any ? ", " : " [");
		puts_to(b, action_names[i]);
		any = 1;
	}
	for (n = 0; n < e->custom_action_count && custom_count < MAX_CUSTOM_ACTIONS; n++) {
		if (!is_sendable(&e->custom_actions[n]))
			continue;
		puts_to(b, any ? ", " : " [");
		put_clean(b, e->custom_actions[n].label, MAX_TEXT, 0, 0);
		custom_count++;
		any = 1;
	}
	if (any)
		puts_to(b, "]");
	if (p->key && *p->key && tree->focus && strcmp(p->key, tree->focus) == 0)
		put_word(b, "*");
	for (child = p->first; child; child = child->next) {
		puts_to(b, "\n");
		put_format(b, tree, child, depth + 1);
	}
}

char *osc508_format(const struct osc508_tree *tree)
{
	struct buffer b = { 0 };
	put(&b, "", 0);
	if (tree && tree->arena->root)
		put_format(&b, tree, tree->arena->root, 0);
	if (b.failed || !tree || tree->arena->failed) {
		buffer_free(&b);
		return NULL;
	}
	return b.data;
}
