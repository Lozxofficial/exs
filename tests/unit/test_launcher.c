/* desktop/exsd/launcher.c: the launcher's entries, search, rows, highlight and scrolling. */
#include <string.h>
#include "check.h"
#include "exs.h"
#include "../../libc/include/exs/input.h"

static struct launcher_app A[6];
static int NA;

/* Terminal, Files (System); Text Editor, Clock (Accessories); Mines (Games); Notes (no category) */
static void load(void) {
    static const char *lines[] = {
        "Terminal|terminal|System|Command line shell\n",
        "Files|files|System|Browse and manage files\n",
        "Text Editor|edit|Accessories|Write text files\n",
        "Clock|clock|Accessories|Time, stopwatch and timer\n",
        "Mines|mines|Games|Clear the field\n",
        "Notes|edit /notes.txt\n",
    };
    NA = 0;
    for (int i = 0; i < 6; i++) NA += launcher_parse(lines[i], &A[NA]);
}

static int is_row(struct launcher_row r, enum launcher_kind k, int app) { return r.kind == k && r.app == app; }

TEST(launcher_parse_fields, "LLR-DESK-LAUNCH-001") {
    struct launcher_app a;
    CHECK(launcher_parse("Clock|clock|Accessories|Time, stopwatch and timer\n", &a));
    CHECK_STR(a.name, "Clock");
    CHECK_STR(a.command, "clock");
    CHECK_STR(a.category, "Accessories");
    CHECK_STR(a.description, "Time, stopwatch and timer");
    /* only a name and a command: category Other, no description; spaces trimmed, CR ignored */
    CHECK(launcher_parse("  Text Editor | edit /etc/motd \r\n", &a));
    CHECK_STR(a.name, "Text Editor");
    CHECK_STR(a.command, "edit /etc/motd");
    CHECK_STR(a.category, "Other");
    CHECK_STR(a.description, "");
    CHECK(launcher_parse("A|b||desc", &a));
    CHECK_STR(a.category, "Other");
    CHECK_STR(a.description, "desc");
    /* the description keeps its bars */
    CHECK(launcher_parse("A|b|C|one|two", &a));
    CHECK_STR(a.description, "one|two");
}

TEST(launcher_parse_rejects, "LLR-DESK-LAUNCH-001") {
    struct launcher_app a;
    CHECK(!launcher_parse("# a comment|x\n", &a));
    CHECK(!launcher_parse("   # indented comment|x", &a));
    CHECK(!launcher_parse("\n", &a));
    CHECK(!launcher_parse("", &a));
    CHECK(!launcher_parse("No command", &a));
    CHECK(!launcher_parse("No command|", &a));
    CHECK(!launcher_parse("|command only", &a));
    CHECK(!launcher_parse("  |  |x", &a));
}

TEST(launcher_parse_truncates, "LLR-DESK-LAUNCH-001") {
    struct launcher_app a;
    char line[600];
    memset(line, 'n', 100);
    line[100] = '|';
    memset(line + 101, 'c', 300);
    strcpy(line + 401, "|categorycategorycategorycategory|");
    memset(line + 435, 'd', 150);
    line[585] = 0;
    CHECK(launcher_parse(line, &a));
    CHECK_EQ((int)strlen(a.name), (int)sizeof(a.name) - 1);
    CHECK_EQ((int)strlen(a.command), (int)sizeof(a.command) - 1);
    CHECK_EQ((int)strlen(a.category), (int)sizeof(a.category) - 1);
    CHECK_EQ((int)strlen(a.description), (int)sizeof(a.description) - 1);
    CHECK(a.name[0] == 'n' && a.command[0] == 'c' && a.category[0] == 'c' && a.description[0] == 'd');
}

TEST(launcher_match_scores, "LLR-DESK-LAUNCH-002") {
    load();
    CHECK_EQ(launcher_match(&A[2], ""), 1);
    CHECK_EQ(launcher_match(&A[2], "tex"), 400);   /* name starts with it */
    CHECK_EQ(launcher_match(&A[2], "TEXT ed"), 400); /* ignoring case */
    CHECK_EQ(launcher_match(&A[2], "edi"), 300);   /* a word of the name */
    CHECK_EQ(launcher_match(&A[0], "rmi"), 200);   /* inside the name */
    CHECK_EQ(launcher_match(&A[2], "ed"), 300);    /* "Text Editor": a later match is a word start */
    CHECK_EQ(launcher_match(&A[5], "edit"), 150);  /* the command starts with it */
    CHECK_EQ(launcher_match(&A[5], "notes.txt"), 100); /* the command contains it */
    CHECK_EQ(launcher_match(&A[3], "stopwatch"), 50);  /* the description */
    CHECK_EQ(launcher_match(&A[4], "GAMES"), 50);      /* the category */
    CHECK_EQ(launcher_match(&A[4], "zzz"), 0);
    CHECK_EQ(launcher_match(&A[4], "mines and more"), 0); /* longer than anything */
    CHECK_EQ(launcher_match(&A[3], "w"), 0);   /* one letter: names only */
    CHECK_EQ(launcher_match(&A[5], "/"), 0);
    CHECK_EQ(launcher_match(&A[3], "k"), 200);
}

TEST(launcher_rows_by_category, "LLR-DESK-LAUNCH-003") {
    load();
    struct launcher_row r[LAUNCHER_MAX_ROWS];
    int n = launcher_rows(A, NA, "", 0, 0, r, LAUNCHER_MAX_ROWS);
    CHECK_EQ(n, 10);
    CHECK(is_row(r[0], LAUNCHER_HEADING, 0)); /* System */
    CHECK(is_row(r[1], LAUNCHER_APP, 0));
    CHECK(is_row(r[2], LAUNCHER_APP, 1));
    CHECK(is_row(r[3], LAUNCHER_HEADING, 2)); /* Accessories */
    CHECK(is_row(r[4], LAUNCHER_APP, 2));
    CHECK(is_row(r[5], LAUNCHER_APP, 3));
    CHECK(is_row(r[6], LAUNCHER_HEADING, 4)); /* Games */
    CHECK(is_row(r[7], LAUNCHER_APP, 4));
    CHECK(is_row(r[8], LAUNCHER_HEADING, 5)); /* Other */
    CHECK(is_row(r[9], LAUNCHER_APP, 5));
    /* recent apps first, under their own heading; out-of-range indices are skipped */
    int recent[] = {3, 99, 0};
    n = launcher_rows(A, NA, "", recent, 3, r, LAUNCHER_MAX_ROWS);
    CHECK_EQ(n, 13);
    CHECK(is_row(r[0], LAUNCHER_HEADING, -1));
    CHECK(is_row(r[1], LAUNCHER_APP, 3));
    CHECK(is_row(r[2], LAUNCHER_APP, 0));
    CHECK(is_row(r[3], LAUNCHER_HEADING, 0));
    /* never more than max */
    CHECK_EQ(launcher_rows(A, NA, "", recent, 3, r, 4), 4);
    CHECK_EQ(launcher_rows(A, 0, "", 0, 0, r, LAUNCHER_MAX_ROWS), 0);
}

TEST(launcher_rows_search, "LLR-DESK-LAUNCH-003") {
    load();
    struct launcher_row r[LAUNCHER_MAX_ROWS];
    /* "e": a word of Text Editor starts with it, it is inside Terminal, Files, Mines and
     * Notes (and Clock's category and description, but one letter only picks names) */
    int n = launcher_rows(A, NA, "e", 0, 0, r, LAUNCHER_MAX_ROWS);
    CHECK_EQ(n, 6);
    CHECK(is_row(r[0], LAUNCHER_APP, 2));
    CHECK(is_row(r[1], LAUNCHER_APP, 0)); /* equal scores keep file order */
    CHECK(is_row(r[2], LAUNCHER_APP, 1));
    CHECK(is_row(r[3], LAUNCHER_APP, 4));
    CHECK(is_row(r[4], LAUNCHER_APP, 5));
    CHECK(is_row(r[5], LAUNCHER_RUN, -1));
    /* "es": inside the names of Files, Mines and Notes, then in Text Editor's description
     * and Clock's category */
    n = launcher_rows(A, NA, "es", 0, 0, r, LAUNCHER_MAX_ROWS);
    CHECK_EQ(n, 6);
    CHECK(is_row(r[0], LAUNCHER_APP, 1));
    CHECK(is_row(r[1], LAUNCHER_APP, 4));
    CHECK(is_row(r[2], LAUNCHER_APP, 5));
    CHECK(is_row(r[3], LAUNCHER_APP, 2));
    CHECK(is_row(r[4], LAUNCHER_APP, 3));
    CHECK(is_row(r[5], LAUNCHER_RUN, -1));
    n = launcher_rows(A, NA, "c", 0, 0, r, LAUNCHER_MAX_ROWS);
    CHECK(is_row(r[0], LAUNCHER_APP, 3)); /* Clock: name starts with c */
    n = launcher_rows(A, NA, "nothing like it", 0, 0, r, LAUNCHER_MAX_ROWS);
    CHECK_EQ(n, 1);
    CHECK(is_row(r[0], LAUNCHER_RUN, -1));
    CHECK_EQ(launcher_rows(A, NA, "e", 0, 0, r, 2), 2); /* max applies to matches and Run alike */
    CHECK_EQ(launcher_rows(A, NA, "e", 0, 0, r, 0), 0);
}

TEST(launcher_move_highlight, "LLR-DESK-LAUNCH-004") {
    load();
    struct launcher_row r[LAUNCHER_MAX_ROWS];
    int n = launcher_rows(A, NA, "", 0, 0, r, LAUNCHER_MAX_ROWS);
    CHECK_EQ(launcher_move(r, n, -1, 1), 1);  /* from nothing: the first app */
    CHECK_EQ(launcher_move(r, n, -1, -1), 1);
    CHECK_EQ(launcher_move(r, n, 1, 1), 2);
    CHECK_EQ(launcher_move(r, n, 2, 1), 4);   /* over the heading */
    CHECK_EQ(launcher_move(r, n, 4, -1), 2);
    CHECK_EQ(launcher_move(r, n, 1, -1), 1);  /* stops at the first */
    CHECK_EQ(launcher_move(r, n, 9, 1), 9);   /* and at the last */
    CHECK_EQ(launcher_move(r, n, 1, 3), 5);   /* three apps down */
    CHECK_EQ(launcher_move(r, n, 1, n), 9);   /* End */
    CHECK_EQ(launcher_move(r, n, 9, -n), 1);  /* Home */
    CHECK_EQ(launcher_move(r, n, 0, 1), 1);   /* from a heading: the first app */
    CHECK(launcher_selectable(r, n, 1) && !launcher_selectable(r, n, 0) && !launcher_selectable(r, n, n) &&
          !launcher_selectable(r, n, -1));
    struct launcher_row h[2] = {{LAUNCHER_HEADING, 0}, {LAUNCHER_HEADING, 1}};
    CHECK_EQ(launcher_move(h, 2, -1, 1), -1); /* nothing to highlight */
    CHECK_EQ(launcher_move(h, 0, -1, 1), -1);
}

TEST(launcher_scroll_keeps_highlight_visible, "LLR-DESK-LAUNCH-005") {
    load();
    struct launcher_row r[LAUNCHER_MAX_ROWS];
    int n = launcher_rows(A, NA, "", 0, 0, r, LAUNCHER_MAX_ROWS);
    /* 4 headings of 28 and 6 apps of 44: 376 pixels */
    CHECK_EQ(launcher_rows_height(r, 0, n), 4 * LAUNCHER_HEAD_H + 6 * LAUNCHER_ROW_H);
    CHECK_EQ(launcher_rows_height(r, 3, 3), 0);
    int h = 3 * LAUNCHER_ROW_H; /* 132 pixels */
    CHECK_EQ(launcher_scroll(r, n, 0, 1, h), 0);  /* visible already */
    CHECK_EQ(launcher_scroll(r, n, 0, 4, h), 2);  /* rows 0..4 are 188 high: from 2, 116 */
    CHECK_EQ(launcher_scroll(r, n, 0, 9, h), 7);  /* the last one, as little as possible: 116 */
    CHECK_EQ(launcher_scroll(r, n, 7, 4, h), 3);  /* going up: with its heading */
    CHECK_EQ(launcher_scroll(r, n, 7, 2, h), 2);  /* no heading just above */
    CHECK_EQ(launcher_scroll(r, n, 9, -1, h), 7); /* no empty space below the last row */
    CHECK_EQ(launcher_scroll(r, n, 50, -1, h), 7);
    CHECK_EQ(launcher_scroll(r, n, -5, -1, h), 0);
    CHECK_EQ(launcher_scroll(r, n, 5, -1, 1000), 0); /* everything fits */
    CHECK_EQ(launcher_scroll(r, 0, 3, -1, h), 0);
    CHECK_EQ(launcher_scroll(r, n, 0, 9, 10), 9);    /* even when not even one row fits */
}

TEST(launcher_remember_recent, "LLR-DESK-LAUNCH-006") {
    int rec[LAUNCHER_RECENT], n = 0;
    n = launcher_remember(rec, n, 4);
    CHECK_EQ(n, 1);
    CHECK_EQ(rec[0], 4);
    n = launcher_remember(rec, n, 2);
    n = launcher_remember(rec, n, 7);
    CHECK_EQ(n, 3);
    CHECK(rec[0] == 7 && rec[1] == 2 && rec[2] == 4);
    n = launcher_remember(rec, n, 2); /* again: to the front, once */
    CHECK_EQ(n, 3);
    CHECK(rec[0] == 2 && rec[1] == 7 && rec[2] == 4);
    n = launcher_remember(rec, n, 9); /* full: the oldest goes */
    CHECK_EQ(n, 3);
    CHECK(rec[0] == 9 && rec[1] == 2 && rec[2] == 7);
    n = launcher_remember(rec, n, 9);
    CHECK(rec[0] == 9 && rec[1] == 2 && rec[2] == 7);
}

TEST(launcher_edit_search, "LLR-DESK-LAUNCH-007") {
    char q[6] = "";
    CHECK(launcher_edit(q, sizeof(q), 0, 'c'));
    CHECK(launcher_edit(q, sizeof(q), 0, 'L'));
    CHECK(launcher_edit(q, sizeof(q), 0, ' '));
    CHECK(launcher_edit(q, sizeof(q), 0, '~'));
    CHECK_STR(q, "cL ~");
    CHECK(launcher_edit(q, sizeof(q), 0, 'k'));
    CHECK(!launcher_edit(q, sizeof(q), 0, 'x')); /* full */
    CHECK_STR(q, "cL ~k");
    CHECK(!launcher_edit(q, sizeof(q), KEY_TAB, '\t')); /* not printable */
    CHECK(!launcher_edit(q, sizeof(q), KEY_UP, 0));
    CHECK(!launcher_edit(q, sizeof(q), 0, 127));
    CHECK(!launcher_edit(q, sizeof(q), 0, 0xE9));
    CHECK(launcher_edit(q, sizeof(q), KEY_BACKSPACE, 8));
    CHECK_STR(q, "cL ~");
    for (int i = 0; i < 4; i++) CHECK(launcher_edit(q, sizeof(q), KEY_BACKSPACE, 8));
    CHECK(!launcher_edit(q, sizeof(q), KEY_BACKSPACE, 8)); /* empty already */
    CHECK_STR(q, "");
}
