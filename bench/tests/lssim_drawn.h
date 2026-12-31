/* Where a page of lssim's -d dump draws a key: a test taps on what is there,
   not on a place that was right once. Rows read "%3d " and then the cells. */
#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The middle of the last `label` on the page: keys stand below what they act on. */
static bool drawn_at(const char *page, const char *label, int *col, int *row)
{
    bool found = false;
    const int len = (int)strlen(label);
    for (const char *line = page; line && *line;) {
        const char *end = strchr(line, '\n');
        const int n = end ? (int)(end - line) : (int)strlen(line);
        char *cells = NULL;
        const int r = (int)strtol(line, &cells, 10);
        if (cells == line + 3 && *cells == ' ')
            for (int i = 4; i + len <= n; i++)
                if (!memcmp(line + i, label, (size_t)len)) { *row = r; *col = i - 4 + len / 2; found = true; }
        line = end ? end + 1 : NULL;
    }
    return found;
}

/* The cell of a page at a column and row, or 0 off its edge. */
__attribute__((unused)) static char drawn_cell(const char *page, int col, int row)
{
    for (const char *line = page; line && *line;) {
        const char *end = strchr(line, '\n');
        const int n = end ? (int)(end - line) : (int)strlen(line);
        char *cells = NULL;
        if ((int)strtol(line, &cells, 10) == row && cells == line + 3 && *cells == ' ')
            return col >= 0 && 4 + col < n ? line[4 + col] : 0;
        line = end ? end + 1 : NULL;
    }
    return 0;
}

/* `value` stands inside the frame of the key named `label`, on the line under the name. */
__attribute__((unused)) static bool drawn_value(const char *page, const char *label, const char *value)
{
    int c = 0, r = 0;
    char key[128];
    if (!drawn_at(page, label, &c, &r)) return false;
    int a = c, n = 0;
    while (a > 0 && drawn_cell(page, a, r + 1) != '|') a--;
    for (char ch; n < 127 && (ch = drawn_cell(page, a + 1 + n, r + 1)) != 0 && ch != '|'; n++) key[n] = ch;
    key[n] = 0;
    return strstr(key, value) != NULL;
}

/* The - or + of the level key named `label`: the nearest one on its side, inside the frame. */
__attribute__((unused)) static bool drawn_end(const char *page, const char *label, char sign, int *col, int *row)
{
    if (!drawn_at(page, label, col, row)) return false;
    for (int c = *col, ch; (ch = drawn_cell(page, c, *row)) != 0 && ch != '|'; c += sign == '+' ? 1 : -1)
        if (ch == sign) { *col = c; return true; }
    return false;
}
