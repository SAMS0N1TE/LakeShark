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
