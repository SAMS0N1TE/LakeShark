/* See subghz_presses.h. */
#include "subghz_presses.h"
#include "../../../app-sdk/lib/lap_press.h"
#include "../../../app-sdk/lib/lap_bits.h"

#include <stdio.h>
#include <string.h>

/* A held button repeats its code for seconds; the same one after this long
   is another press. */
#define AGAIN_MS 10000

static bool came_again(const rec_watch_event_t *e)
{
    return e->first_boot != e->last_boot || e->last_ms > e->first_ms + AGAIN_MS;
}
/* `a` was heard before `b` came and after it. */
static bool came_back(const rec_watch_event_t *a, const rec_watch_event_t *b)
{
    return a->first_boot == b->first_boot && a->last_boot == b->first_boot &&
           a->first_ms < b->first_ms && a->last_ms > b->first_ms;
}

/* Another remote of the same kind. A long code has its remote's number in it,
   28 bits or more in a row that every press shares; of two remotes the longest
   equal run was 21 in 4,500 made-up pairs, and about half of their bits are equal
   by chance. A sensor whose reading moved keeps most of its bits and stays in. */
static bool other_remote(const uint8_t *a, int na, const uint8_t *b, int nb)
{
    int alike, over, run = 0, best = 0;
    const int at = lap_bits_lay(a, na, b, nb, 12, &alike, &over);
    for (int i = 0; i < nb; i++) {
        run = at + i >= 0 && at + i < na && a[at + i] == b[i] ? run + 1 : 0;
        if (run > best) best = run;
    }
    return over >= 48 && best < 24 && alike * 4 < over * 3;
}

void subghz_presses(press_set_t *out, const rec_watch_event_t *e, int events, int slot,
                    int (*pulses)(uint32_t id, int32_t *us), int32_t *work)
{
    memset(out, 0, sizeof(*out));
    if (slot < 0 || slot >= events) return;
    lap_press_t mine, other;
    if (!lap_press_read(work, pulses(e[slot].id, work), &mine)) return;
    mine.fsk = e[slot].deviation_hz != 0;
    uint8_t own[PRESS_BITS], its[PRESS_BITS];
    const int own_n = lap_press_bits(work, pulses(e[slot].id, work), own, PRESS_BITS);

    uint8_t from[REC_WATCH_SLOTS];
    int n = 0;
    from[n++] = (uint8_t)slot;
    for (int i = 0; i < events && n < REC_WATCH_SLOTS; i++) {
        if (i == slot) continue;
        const uint32_t a = e[i].frequency, b = e[slot].frequency;
        if ((a > b ? a - b : b - a) > 500000 || !lap_press_read(work, pulses(e[i].id, work), &other)) continue;
        other.fsk = e[i].deviation_hz != 0;
        const int is = lap_press_is(&mine, &other);
        if (is != LAP_PRESS_SAME && is != LAP_PRESS_OTHER_CODE) continue;
        if (own_n >= 48 && other_remote(own, own_n, its, lap_press_bits(work, pulses(e[i].id, work), its, PRESS_BITS))) { out->others++; continue; }
        from[n++] = (uint8_t)i;
    }
    /* The ones heard last, oldest first, the opened one always among them. */
    for (int i = 2; i < n; i++)
        for (int k = i; k > 1 && e[from[k]].order > e[from[k - 1]].order; k--) {
            const uint8_t t = from[k]; from[k] = from[k - 1]; from[k - 1] = t;
        }
    bool again = false;
    for (int i = 0; i < n; i++) {
        again |= came_again(&e[from[i]]);
        for (int k = 0; k < n; k++) again |= k != i && came_back(&e[from[i]], &e[from[k]]);
    }
    int shown = n < PRESS_CODES ? n : PRESS_CODES;
    for (int i = 1; i < shown; i++)
        for (int k = i; k > 0 && e[from[k]].order < e[from[k - 1]].order; k--) {
            const uint8_t t = from[k]; from[k] = from[k - 1]; from[k - 1] = t;
        }
    out->codes = (uint8_t)n;
    out->shown = (uint8_t)shown;

    int base = 0, low = 0;
    for (int i = 0; i < shown; i++) {
        press_code_t *c = &out->code[i];
        c->id = e[from[i]].id;
        c->heard = e[from[i]].count;
        c->slot = from[i];
        c->n = (uint8_t)lap_press_bits(work, pulses(c->id, work), c->bit, PRESS_BITS);
        if (c->n > out->code[base].n) base = i;
    }
    for (int i = 0; i < shown; i++) {
        press_code_t *c = &out->code[i];
        int alike, over;
        if (i != base && c->n) c->at = (int8_t)lap_bits_lay(out->code[base].bit, out->code[base].n, c->bit, c->n, 12, &alike, &over);
        if (c->at < low) low = c->at;
    }
    int cols = 0;
    for (int i = 0; i < shown; i++) {
        press_code_t *c = &out->code[i];
        c->at = (int8_t)(c->at - low);
        lap_bits_add(out->tally, PRESS_BITS, c->bit, c->n, c->at);
        if (c->at + c->n > cols) cols = c->at + c->n;
    }
    out->cols = (uint8_t)(cols > PRESS_BITS ? PRESS_BITS : cols);
    out->first = PRESS_BITS;
    for (int i = 0; i < out->cols; i++) {
        if (out->tally[i] != LAP_BITS_CHANGED) { out->stays++; continue; }
        if (i < out->first) out->first = (uint8_t)i;
        out->last = (uint8_t)i;
        out->changes++;
    }

    if (n == 1) out->verdict = again ? PRESS_FIXED : PRESS_ONE;
    /* A button or a reading sits together in a few bits, and noise damages one
       here and there. A hopping part is long and half of it changes with each
       press, and what names the remote stays beside it; two remotes of one make
       differ all over a short code. */
    else if (out->changes && (out->last - out->first < 8 || out->changes * 6 <= out->cols)) out->verdict = PRESS_FEW;
    else if (n >= 3 && !again && out->cols >= 40 && out->stays >= 16 && out->changes >= 12) out->verdict = PRESS_ROLLING;
    else out->verdict = PRESS_DIFFERENT;
}

const char *subghz_presses_word(const press_set_t *p)
{
    static const char *const WORD[] = { "NO CODE IN IT", "ONE PRESS SO FAR", "THE SAME CODE EACH TIME",
                                        "ONE SENDER, A FEW BITS CHANGE", "DIFFERENT CODES", "ROLLING CODE" };
    return WORD[p->verdict];
}

void subghz_presses_why(const press_set_t *p, char *out, size_t n)
{
    const unsigned codes = p->codes, bits = p->cols;
    unsigned heard = 0;
    for (int i = 0; i < p->shown; i++) heard += p->code[i].heard;
    switch (p->verdict) {
    case PRESS_ONE:
        if (bits) snprintf(out, n, "%u bits; the next press says if they change", bits);
        else snprintf(out, n, "The next press says if the code changes");
        break;
    case PRESS_FIXED: snprintf(out, n, "Heard x%u, nothing changed", heard); break;
    case PRESS_FEW:
        if (p->changes == 1) snprintf(out, n, "%u codes, only bit %u differs", codes, p->first + 1u);
        else if (p->last - p->first < 8) snprintf(out, n, "%u codes, only bits %u to %u differ", codes, p->first + 1u, p->last + 1u);
        else snprintf(out, n, "%u codes, %u of %u bits differ", codes, p->changes, bits);
        break;
    case PRESS_ROLLING: snprintf(out, n, "%u codes, none came back; %u/%u bits stay", codes, p->stays, bits); break;
    case PRESS_DIFFERENT:
        if (bits) snprintf(out, n, "%u codes, %u of %u bits differ", codes, p->changes, bits);
        else snprintf(out, n, "%u codes from the same sort of sender", codes);
        break;
    default: snprintf(out, n, "No repeated frame of long and short pulses");
    }
}
