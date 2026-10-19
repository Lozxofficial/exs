// The application launcher's model for exsd: reading its entries, matching
// them against what is typed, the rows the menu shows and moving the
// highlight through them. Pure functions of their arguments (no server state,
// no files), so the host unit tests can check them (tests/unit/test_launcher.c).
// Loading the files and drawing the menu are in menu.c.
#pragma once
#include <stdbool.h>

#define LAUNCHER_MAX_APPS 64
#define LAUNCHER_MAX_ROWS (2 * LAUNCHER_MAX_APPS + 2)
#define LAUNCHER_QUERY_MAX 64 // bytes of the search text, its terminating zero included
#define LAUNCHER_RECENT 3     // recently started apps listed first
#define LAUNCHER_ROW_H 44     // height of an app (or Run) row
#define LAUNCHER_HEAD_H 28    // height of a category heading

// One entry of /etc/desktop/apps or of a file in /usr/share/desktop/apps.d:
//     Name|command[|category[|description]]
struct launcher_app {
    char name[48];
    char command[160];
    char category[24]; // "Other" when the line names none
    char description[96];
};

enum launcher_kind {
    LAUNCHER_HEADING, // a category name (app: an app of that category), or "Recent" (app: -1)
    LAUNCHER_APP,     // app: the index of the app
    LAUNCHER_RUN,     // runs the search text as a command (app: -1)
};

struct launcher_row {
    enum launcher_kind kind;
    int app;
};

// Reads one line (its line break, if any, is ignored). Fields are trimmed of
// spaces and cut to their size. False for comments (#), blank lines and lines
// without a name and a command.
bool launcher_parse(const char *line, struct launcher_app *out);

// How well an app matches the search text, ignoring case: 0 no match, 1 for an
// empty query; otherwise 400 when the name starts with it, 300 when a word of
// the name does, 200 when the name contains it; for two characters or more
// also 150 when the command starts with it, 100 when the command contains it,
// 50 when the category or the description does.
int launcher_match(const struct launcher_app *a, const char *query);

// The rows of the menu, at most max. With no search text: a "Recent" heading
// and the recent apps (indices into apps, most recent first), then each
// category in the order it first appears, its heading followed by its apps in
// file order. With search text: the matching apps, best match first (file
// order between equals), then a Run row. Returns the number of rows.
int launcher_rows(const struct launcher_app *apps, int napps, const char *query, const int *recent, int nrecent,
                  struct launcher_row *rows, int max);

// Whether a row can be highlighted (not a heading).
bool launcher_selectable(const struct launcher_row *rows, int n, int i);

// The highlighted row after moving delta selectable rows from sel (negative:
// up), stopping at the first and last ones; from -1, any move goes to the
// first. -1 when no row is selectable.
int launcher_move(const struct launcher_row *rows, int n, int sel, int delta);

// The first row to show in a list list_h pixels high so that row sel is
// visible (with its heading, if it is just above), starting from top and
// scrolling as little as possible; never leaving empty space below the last
// row that scrolling up could fill. sel -1 only keeps top in range.
int launcher_scroll(const struct launcher_row *rows, int n, int top, int sel, int list_h);

// The height in pixels of rows from .. to-1.
int launcher_rows_height(const struct launcher_row *rows, int from, int to);

// Notes that app was started: it goes first in recent (n entries, at most
// LAUNCHER_RECENT), once. Returns the new count.
int launcher_remember(int *recent, int n, int app);

// Edits the search text query (size bytes) with a key press: Backspace
// removes the last character, a printable character (ch 32..126) is added if
// there is room. Returns whether the text changed.
bool launcher_edit(char *query, int size, int key, int ch);
