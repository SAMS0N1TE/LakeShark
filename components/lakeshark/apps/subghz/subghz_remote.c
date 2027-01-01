#include "subghz_remote.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#define fsync _commit
#endif
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define sgr_alloc(n) heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define sgr_alloc(n) calloc(1, n)
#endif

static int within(long v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : (int)v; }

static void set_text(char *out, size_t size, const char *text)
{
    size_t n = 0;
    for (; *text && n + 1 < size; text++)
        if ((unsigned char)*text >= ' ') out[n++] = *text;
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

void sgr_new(sgr_remote_t *r, const char *name)
{
    memset(r, 0, sizeof(*r));
    set_text(r->name, sizeof(r->name), name);
    r->cols = 2;
}

sgr_button_t *sgr_add(sgr_remote_t *r, const char *label)
{
    if (r->n >= SGR_BUTTONS) return NULL;
    sgr_button_t *b = &r->b[r->n];
    memset(b, 0, sizeof(*b));
    set_text(b->label, sizeof(b->label), label);
    b->hue = r->n % SGR_HUES;
    b->w = b->h = b->times = 1;
    b->gap_ms = 100;
    r->n++;
    return b;
}

bool sgr_remove(sgr_remote_t *r, int i)
{
    if (i < 0 || i >= r->n) return false;
    memmove(&r->b[i], &r->b[i + 1], (size_t)(r->n - i - 1) * sizeof(r->b[0]));
    r->n--;
    return true;
}

bool sgr_copy(sgr_remote_t *r, int i)
{
    if (i < 0 || i >= r->n || r->n >= SGR_BUTTONS) return false;
    memmove(&r->b[i + 1], &r->b[i], (size_t)(r->n - i) * sizeof(r->b[0]));
    r->n++;
    return true;
}

bool sgr_move(sgr_remote_t *r, int from, int to)
{
    if (from < 0 || to < 0 || from >= r->n || to >= r->n || from == to) return false;
    const int d = to > from ? 1 : -1;
    sgr_button_t *tmp = sgr_alloc(sizeof(*tmp));
    if (!tmp) return false;
    *tmp = r->b[from];
    for (int i = from; i != to; i += d) r->b[i] = r->b[i + d];
    r->b[to] = *tmp;
    free(tmp);
    return true;
}

void sgr_place(const sgr_remote_t *r, sgr_places_t *out)
{
    uint8_t taken[SGR_ROWS + 4] = {0};
    const int cols = within(r->cols, 1, SGR_COLS);
    memset(out, 0, sizeof(*out));
    int row = 0, col = 0;
    for (int i = 0; i < r->n; i++) {
        const int w = within(r->b[i].w, 1, cols), h = within(r->b[i].h, 1, 2);
        for (;; col++) {
            if (col + w > cols) { col = 0; row++; }
            if (row >= SGR_ROWS) { row = SGR_ROWS - 1; break; }
            const uint8_t mask = (uint8_t)(((1u << w) - 1) << col);
            bool fits = true;
            for (int k = 0; k < h; k++) if (taken[row + k] & mask) fits = false;
            if (!fits) continue;
            for (int k = 0; k < h; k++) taken[row + k] |= mask;
            break;
        }
        out->col[i] = (uint8_t)col;
        out->row[i] = (uint8_t)row;
        if (row + h > out->rows) out->rows = row + h;
    }
}

bool sgr_save(const char *path, const sgr_remote_t *r)
{
    char part[176], old[176];
    if (snprintf(part, sizeof(part), "%s.new", path) >= (int)sizeof(part)) return false;
    snprintf(old, sizeof(old), "%s.old", path);
    FILE *f = fopen(part, "w");
    if (!f) return false;
    bool ok = fprintf(f, "Filetype: LakeShark Remote\nVersion: 1\nName: %s\nColumns: %u\nColour: %u\n",
                      r->name, r->cols, r->hue) > 0;
    for (int i = 0; i < r->n && ok; i++) {
        const sgr_button_t *b = &r->b[i];
        ok = fprintf(f, "%s: %s\nColour: %u\nSize: %u %u\n", b->space ? "Space" : "Key", b->label, b->hue, b->w, b->h) > 0;
        if (ok && !b->space)
            ok = fprintf(f, "Times: %u\nPause: %u\nPower: %u\n", b->times, b->gap_ms, b->power) > 0;
        for (int k = 0; k < b->steps && ok; k++)
            ok = fprintf(f, "Send: %lu %s %s\n", (unsigned long)b->step[k].hz, b->step[k].iq ? "IQ" : "SUB", b->step[k].path) > 0;
    }
    if (ok) ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (fclose(f) != 0) ok = false;
    if (!ok) { unlink(part); return false; }
    /* FAT does not rename over a file: the last one steps aside first. */
    struct stat st;
    unlink(old);
    const bool had = stat(path, &st) == 0;
    if (had && rename(path, old) != 0) { unlink(part); return false; }
    if (rename(part, path) != 0) {
        if (had) (void)rename(old, path);
        return false;
    }
    unlink(old);
    return true;
}

static const char *value_of(const char *line, const char *key)
{
    const size_t n = strlen(key);
    if (strncmp(line, key, n) || line[n] != ':') return NULL;
    line += n + 1;
    while (*line == ' ') line++;
    return line;
}

bool sgr_load(const char *path, sgr_remote_t *r)
{
    char line[SGR_PATH+32];
    FILE *f = fopen(path, "r");
    if (!f) {       /* the power went between the two renames of a save */
        snprintf(line, sizeof(line), "%s.old", path);
        f = fopen(line, "r");
        if (!f) return false;
    }
    sgr_new(r, "");
    sgr_button_t *b = NULL;
    bool ours = false;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        const char *v;
        if ((v = value_of(line, "Filetype"))) ours = !strcmp(v, "LakeShark Remote");
        else if (!ours) break;
        else if ((v = value_of(line, "Name"))) set_text(r->name, sizeof(r->name), v);
        else if ((v = value_of(line, "Columns"))) r->cols = (uint8_t)within(atoi(v), 1, SGR_COLS);
        else if ((v = value_of(line, "Key")) || (v = value_of(line, "Space"))) {
            if (!(b = sgr_add(r, v))) break;
            b->space = line[0] == 'S';
        } else if ((v = value_of(line, "Colour"))) {
            const uint8_t hue = (uint8_t)within(atoi(v), 0, SGR_HUES - 1);
            if (b) b->hue = hue; else r->hue = hue;
        } else if (!b) continue;
        else if ((v = value_of(line, "Size"))) {
            char *end;
            b->w = (uint8_t)within(strtol(v, &end, 10), 1, SGR_COLS);
            b->h = (uint8_t)within(strtol(end, NULL, 10), 1, 2);
        } else if ((v = value_of(line, "Times"))) b->times = (uint8_t)within(atoi(v), 1, SGR_TIMES);
        else if ((v = value_of(line, "Pause"))) b->gap_ms = (uint16_t)within(atoi(v), 0, 5000);
        else if ((v = value_of(line, "Power"))) b->power = (uint8_t)within(atoi(v), 0, 15);
        else if ((v = value_of(line, "Send")) && b->steps < SGR_STEPS) {
            char *end;
            sgr_step_t *s = &b->step[b->steps];
            s->hz = (uint32_t)strtoul(v, &end, 10);
            while (*end == ' ') end++;
            s->iq = !strncmp(end, "IQ ", 3);
            end += strcspn(end, " ");
            while (*end == ' ') end++;
            if (!*end || strlen(end) >= sizeof(s->path)) continue;
            strcpy(s->path, end);
            b->steps++;
        }
    }
    fclose(f);
    return ours;
}

/* A save the power cut between its two renames leaves NAME.old and a whole
   NAME.new, and no NAME: the list would not show that remote. */
void sgr_recover(const char *dir)
{
    for (int found = 1, i = 0; found && i < 8; i++) {
        found = 0;
        DIR *d = opendir(dir);
        if (!d) return;
        char path[160], old[176], part[176];
        for (struct dirent *e; !found && (e = readdir(d)) != NULL;) {
            const size_t len = strlen(e->d_name), ext = strlen(SGR_EXT ".old");
            struct stat st;
            if (len <= ext || strcmp(e->d_name + len - ext, SGR_EXT ".old")) continue;
            if (snprintf(path, sizeof(path), "%s/%.*s", dir, (int)(len - 4), e->d_name) >= (int)sizeof(path)) continue;
            found = stat(path, &st) != 0;
        }
        closedir(d);                    /* FAT: no rename while the folder is being read */
        if (!found) return;
        snprintf(old, sizeof(old), "%s.old", path);
        snprintf(part, sizeof(part), "%s.new", path);
        if (rename(part, path) == 0) unlink(old);
        else if (rename(old, path) != 0) return;
    }
}

int sgr_repath(const char *dir, const char *from, const char *to)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    sgr_remote_t *r = sgr_alloc(sizeof(*r));
    const size_t n = strlen(from);
    int done = 0;
    for (struct dirent *e; r && (e = readdir(d)) != NULL;) {
        const size_t len = strlen(e->d_name), ext = strlen(SGR_EXT);
        char path[160], now[SGR_PATH];
        if (len <= ext || strcmp(e->d_name + len - ext, SGR_EXT)) continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (!sgr_load(path, r)) continue;
        bool changed = false;
        for (int i = 0; i < r->n; i++) for (int k = 0; k < r->b[i].steps; k++) {
            char *at = r->b[i].step[k].path;
            if (strncmp(at, from, n) || (at[n] && n && from[n - 1] != '/')) continue;
            if (snprintf(now, sizeof(now), "%s%s", to, at + n) >= (int)sizeof(r->b[i].step[k].path)) continue;
            strcpy(at, now);
            changed = true;
        }
        if (changed && sgr_save(path, r)) done++;
    }
    free(r);
    closedir(d);
    return done;
}
