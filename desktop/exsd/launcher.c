// The launcher's model: entries, search, rows, highlight and scrolling.
#include "launcher.h"
#include <exs/input.h>
#include <string.h>

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

// Copies the field from s to its end (exclusive) into out (size bytes), trimmed of spaces.
static void field(const char *s, const char *end, char *out, int size) {
    while (s < end && (*s == ' ' || *s == '\t')) s++;
    while (end > s && (end[-1] == ' ' || end[-1] == '\t')) end--;
    int n = (int)(end - s);
    if (n > size - 1) n = size - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

bool launcher_parse(const char *line, struct launcher_app *out) {
    const char *end = line + strcspn(line, "\r\n");
    const char *s = line;
    while (s < end && (*s == ' ' || *s == '\t')) s++;
    if (s == end || *s == '#') return false;
    char *fields[4] = {out->name, out->command, out->category, out->description};
    int sizes[4] = {sizeof(out->name), sizeof(out->command), sizeof(out->category), sizeof(out->description)};
    int nf = 0;
    for (; nf < 4; nf++) {
        const char *bar = s;
        while (bar < end && *bar != '|') bar++;
        if (nf == 3) bar = end; // the description may contain bars
        field(s, bar, fields[nf], sizes[nf]);
        if (bar == end) {
            nf++;
            break;
        }
        s = bar + 1;
    }
    for (int i = nf; i < 4; i++) fields[i][0] = 0;
    if (!out->category[0]) strcpy(out->category, "Other");
    return out->name[0] && out->command[0];
}

// Where needle (lower case) starts in hay, ignoring case: its offset, or -1.
static int find(const char *hay, const char *needle, int from) {
    int nl = (int)strlen(needle), hl = (int)strlen(hay);
    for (int i = from; i + nl <= hl; i++) {
        int k = 0;
        while (k < nl && lower((unsigned char)hay[i + k]) == needle[k]) k++;
        if (k == nl) return i;
    }
    return -1;
}

static bool word_start(const char *s, int i) { return i == 0 || s[i - 1] == ' ' || s[i - 1] == '-' || s[i - 1] == '_'; }

int launcher_match(const struct launcher_app *a, const char *query) {
    if (!query[0]) return 1;
    char q[LAUNCHER_QUERY_MAX];
    int n = 0;
    for (; query[n] && n < LAUNCHER_QUERY_MAX - 1; n++) q[n] = (char)lower((unsigned char)query[n]);
    q[n] = 0;
    int at = find(a->name, q, 0);
    if (at == 0) return 400;
    for (int i = at; i >= 0; i = find(a->name, q, i + 1))
        if (word_start(a->name, i)) return 300;
    if (at > 0) return 200;
    if (n < 2) return 0; // one letter only picks names
    at = find(a->command, q, 0);
    if (at == 0) return 150;
    if (at > 0) return 100;
    if (find(a->category, q, 0) >= 0 || find(a->description, q, 0) >= 0) return 50;
    return 0;
}

int launcher_rows(const struct launcher_app *apps, int napps, const char *query, const int *recent, int nrecent,
                  struct launcher_row *rows, int max) {
    int n = 0;
#define ADD(k, a)                                                                                                 \
    do {                                                                                                          \
        if (n < max) rows[n++] = (struct launcher_row){(k), (a)};                                                 \
    } while (0)
    if (query[0]) {
        int score[LAUNCHER_MAX_APPS];
        for (int i = 0; i < napps && i < LAUNCHER_MAX_APPS; i++) {
            int s = launcher_match(&apps[i], query);
            if (!s || n >= max) continue;
            int j = n++; // insertion: after every row scoring as much
            while (j > 0 && score[j - 1] < s) {
                rows[j] = rows[j - 1];
                score[j] = score[j - 1];
                j--;
            }
            rows[j] = (struct launcher_row){LAUNCHER_APP, i};
            score[j] = s;
        }
        ADD(LAUNCHER_RUN, -1);
        return n;
    }
    bool heading = false;
    for (int i = 0; i < nrecent; i++) {
        if (recent[i] < 0 || recent[i] >= napps) continue;
        if (!heading) ADD(LAUNCHER_HEADING, -1);
        heading = true;
        ADD(LAUNCHER_APP, recent[i]);
    }
    for (int i = 0; i < napps; i++) {
        bool seen = false; // the category was listed already
        for (int j = 0; j < i && !seen; j++) seen = !strcmp(apps[j].category, apps[i].category);
        if (seen) continue;
        ADD(LAUNCHER_HEADING, i);
        for (int j = i; j < napps; j++)
            if (!strcmp(apps[j].category, apps[i].category)) ADD(LAUNCHER_APP, j);
    }
#undef ADD
    return n;
}

bool launcher_selectable(const struct launcher_row *rows, int n, int i) {
    return i >= 0 && i < n && rows[i].kind != LAUNCHER_HEADING;
}

int launcher_move(const struct launcher_row *rows, int n, int sel, int delta) {
    int first = 0;
    while (first < n && !launcher_selectable(rows, n, first)) first++;
    if (first == n) return -1;
    if (!launcher_selectable(rows, n, sel)) return first;
    int step = delta < 0 ? -1 : 1, left = delta < 0 ? -delta : delta;
    for (int i = sel + step; left > 0 && i >= 0 && i < n; i += step)
        if (launcher_selectable(rows, n, i)) {
            sel = i;
            left--;
        }
    return sel;
}

int launcher_rows_height(const struct launcher_row *rows, int from, int to) {
    int h = 0;
    for (int i = from; i < to; i++) h += rows[i].kind == LAUNCHER_HEADING ? LAUNCHER_HEAD_H : LAUNCHER_ROW_H;
    return h;
}

int launcher_scroll(const struct launcher_row *rows, int n, int top, int sel, int list_h) {
    if (top > n - 1) top = n - 1;
    if (top < 0) top = 0;
    if (sel >= 0 && sel < n) {
        if (sel < top) top = sel > 0 && rows[sel - 1].kind == LAUNCHER_HEADING ? sel - 1 : sel;
        while (top < sel && launcher_rows_height(rows, top, sel + 1) > list_h) top++;
    }
    while (top > 0 && launcher_rows_height(rows, top - 1, n) <= list_h) top--;
    return top;
}

int launcher_remember(int *recent, int n, int app) {
    int i = 0;
    while (i < n && recent[i] != app) i++;
    if (i == n && n < LAUNCHER_RECENT) n++; // a new one; otherwise the oldest (or itself) goes
    if (i == n) i = n - 1;
    for (; i > 0; i--) recent[i] = recent[i - 1];
    recent[0] = app;
    return n;
}

bool launcher_edit(char *query, int size, int key, int ch) {
    int len = (int)strlen(query);
    if (key == KEY_BACKSPACE) {
        if (!len) return false;
        query[len - 1] = 0;
        return true;
    }
    if (ch < 32 || ch > 126 || len >= size - 1) return false;
    query[len] = (char)ch;
    query[len + 1] = 0;
    return true;
}
