#include "ls_node_lines.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_attr.h"

/* Room for the sixteen rows LEARN asks for at a time. One writer (the client,
   under its lock) and one reader. */
#define RING 8192u
static EXT_RAM_BSS_ATTR uint8_t s_ring[RING];
static atomic_uint s_head, s_tail, s_lost;
static unsigned s_at;                   /* end of the line being written */
static unsigned s_len;
static enum { START, OURS, SKIP, THEIRS } s_in;
static atomic_bool s_up, s_say_due;
static char s_say[LS_NODE_SAY];

void ls_node_lines_reset(void)
{
    s_in = START;
    atomic_store(&s_up, false);
    atomic_store(&s_say_due, false);
}

size_t ls_node_lines_take(const uint8_t *p, size_t n)
{
    size_t i = 0;
    atomic_store(&s_up, true);
    for (; i < n; i++) {
        const uint8_t c = p[i];
        if (s_in == START) {
            if (c != '{') break;
            s_in = OURS;
            s_at = atomic_load(&s_head);
            s_len = 0;
        }
        if (s_in == THEIRS) break;
        if (s_in == OURS && (++s_len >= LS_NODE_LINE || s_at - atomic_load(&s_tail) >= RING)) {
            s_in = SKIP;
            atomic_fetch_add(&s_lost, 1);
        }
        if (s_in == OURS) s_ring[s_at++ % RING] = c;
        if (c != '\n') continue;
        if (s_in == OURS) atomic_store(&s_head, s_at);
        s_in = START;
    }
    /* A line of the app's own may be cut anywhere too: its next piece is not ours. */
    if (i < n) s_in = p[n - 1] == '\n' ? START : THEIRS;
    return i;
}

bool ls_node_lines_waiting(void) { return atomic_load(&s_head) != atomic_load(&s_tail); }
uint32_t ls_node_lines_lost(void) { return atomic_load(&s_lost); }
bool ls_node_linked(void) { return atomic_load(&s_up); }

int ls_node_lines_next(char *out, size_t cap)
{
    unsigned t = atomic_load(&s_tail);
    const unsigned h = atomic_load(&s_head);
    size_t n = 0;
    while (t != h) {
        const char c = (char)s_ring[t++ % RING];
        if (c == '\n') break;
        if (c != '\r' && n + 1 < cap) out[n++] = c;
    }
    out[n] = 0;
    atomic_store(&s_tail, t);
    return (int)n;
}

bool ls_node_say(const char *line)
{
    const size_t n = strlen(line);
    if (!ls_node_linked() || atomic_load(&s_say_due) || n >= sizeof(s_say)) return false;
    memcpy(s_say, line, n + 1);
    atomic_store(&s_say_due, true);
    return true;
}

size_t ls_node_say_take(char *out, size_t cap)
{
    if (!atomic_load(&s_say_due) || !atomic_load(&s_up)) return 0;
    const size_t n = strlen(s_say);
    if (n > cap) return 0;
    memcpy(out, s_say, n);
    atomic_store(&s_say_due, false);
    return n;
}
