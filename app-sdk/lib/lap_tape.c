/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lap_tape.h"
#include "lakeshark_app.h"
#include <stdio.h>
#include <string.h>

#define HEAD 128u
#define BLOCK 2064u
#define LOAD 31u                        /* blocks in one job: a job may be 64 KB */
#define JOBS 4u

typedef struct { uint64_t first; float step; uint16_t pairs, spare; } mark_t;
_Static_assert(sizeof(lap_tape_info_t) == HEAD, "tape header");
_Static_assert(sizeof(mark_t) + LAP_TAPE_PAIRS == BLOCK, "tape block");

_Static_assert(LAP_TAPE_MEM(4) == HEAD + 4 * LOAD * BLOCK, "tape memory");

static int open_with(lap_tape_t *t, const char *path, void *mem, size_t bytes)
{
    if (t->state != LAP_TAPE_IDLE && t->state != LAP_TAPE_ENDED) return LAP_SD_EBUSY;
    if (!mem || bytes < LAP_TAPE_MEM(JOBS)) return LAP_SD_EINVAL;
    memset(t, 0, sizeof(*t));
    for (unsigned i = 0; i < JOBS; i++) t->job[i] = -1;
    snprintf(t->path, sizeof(t->path), "%s", path);
    t->ring = mem;
    t->room = (uint32_t)((bytes - HEAD) / (LOAD * BLOCK)) * LOAD;
    return 0;
}
static void close_with(lap_tape_t *t, int error)
{
    t->ring = NULL; t->state = LAP_TAPE_IDLE;
    if (error) t->error = error;
}

/* ---- recording ---------------------------------------------------------- */

int lap_tape_record(lap_tape_t *t, const char *path, const lap_tape_info_t *info, void *mem, size_t bytes)
{
    const int rc = open_with(t, path, mem, bytes);
    if (rc) return rc;
    t->info = *info;
    memcpy(t->info.magic, "LSTAPE4", 8);
    t->info.header = HEAD; t->info.block = BLOCK;
    t->state = LAP_TAPE_RECORDING;
    return 0;
}
void lap_tape_put(lap_tape_t *t, const int16_t *iq, int pairs, uint64_t first)
{
    if (t->state != LAP_TAPE_RECORDING || pairs < 1) return;
    if (pairs > LAP_TAPE_PAIRS) pairs = LAP_TAPE_PAIRS;
    if (t->in - t->out >= t->room) { t->lost++; return; }
    uint8_t *b = t->ring + HEAD + (t->in % t->room) * BLOCK, *o = b + sizeof(mark_t);
    /* The step puts 3.5 standard deviations into the eight steps of a side. */
    int32_t sum = 0, n = 0;
    for (int i = 0; i < 2 * pairs; i += 13, n++) sum += iq[i] < 0 ? -iq[i] : iq[i];
    float step = 1.2533f * 3.5f / 7.5f * (float)sum / (float)n;
    if (step < 1) step = 1;
    const mark_t m = { first, step, (uint16_t)pairs, 0 };
    memcpy(b, &m, sizeof(m));
    const int32_t k = (int32_t)(65536.0f / step), half = 8 << 16;
    for (int i = 0; i < pairs; i++) {
        int32_t re = (iq[2 * i] * (int64_t)k + half) >> 16, im = (iq[2 * i + 1] * (int64_t)k + half) >> 16;
        if ((uint32_t)re > 15) re = re < 0 ? 0 : 15;
        if ((uint32_t)im > 15) im = im < 0 ? 0 : 15;
        o[i] = (uint8_t)(re << 4 | im);
    }
    if (pairs < LAP_TAPE_PAIRS) memset(o + pairs, 0x88, (size_t)(LAP_TAPE_PAIRS - pairs));
    t->in++;
}
/* Jobs do not always run in the order they were given, so each says where in the file it goes;
 * only the first, which makes the file, has to be through before the others. */
static void write_out(lap_tape_t *t)
{
    bool busy = false;
    for (unsigned i = 0; i < JOBS; i++) {
        if (t->job[i] < 0) continue;
        const int r = lap_sd_poll(t->job[i]);
        if (r == LAP_SD_PENDING) { busy = true; continue; }
        t->job[i] = -1;
        if (r != t->got[i]) { t->error = r < 0 ? r : LAP_SD_EIO; t->state = LAP_TAPE_CLOSING; t->in = t->out; continue; }
        t->blocks += (uint32_t)t->got[i] / BLOCK;
    }
    for (unsigned i = 0; i < JOBS - 1; i++) {           /* one slot stays free for the app */
        if (t->job[i] >= 0) continue;
        uint32_t n = t->in - t->out;
        if (n < LOAD && !(t->state == LAP_TAPE_CLOSING && n)) break;
        if (n > LOAD) n = LOAD;
        if (n > t->room - t->out % t->room) n = t->room - t->out % t->room;
        if (t->out && !t->blocks) break;                /* the file is not there yet */
        uint8_t *from = t->ring + HEAD + (t->out % t->room) * BLOCK;
        uint32_t at = HEAD + t->out * BLOCK, len = n * BLOCK;
        if (!t->out) { from = t->ring; memcpy(from, &t->info, HEAD); at = 0; len += HEAD; }
        const int job = lap_sd_write(t->path, at, from, len);
        if (job < 0) { if (job != LAP_SD_EBUSY) { t->error = job; t->state = LAP_TAPE_CLOSING; t->in = t->out; } break; }
        t->job[i] = job; t->got[i] = (int32_t)len; t->out += n; busy = true;
    }
    if (t->state == LAP_TAPE_CLOSING && !busy && t->in == t->out) close_with(t, 0);
}

/* ---- playing ------------------------------------------------------------ */

int lap_tape_play(lap_tape_t *t, const char *path, void *mem, size_t bytes)
{
    const int rc = open_with(t, path, mem, bytes);
    if (rc) return rc;
    t->state = LAP_TAPE_OPENING;
    t->job[0] = lap_sd_size(path); t->what[0] = 1;
    if (t->job[0] < 0) { close_with(t, t->job[0]); return t->error; }
    return 0;
}
/* The loads go round four places: load n is read into place n % 4. */
static void read_in(lap_tape_t *t)
{
    if (t->state == LAP_TAPE_OPENING) {
        const int r = lap_sd_poll(t->job[0]);
        if (r == LAP_SD_PENDING) return;
        t->job[0] = -1;
        if (r < 0) { close_with(t, r); return; }
        if (t->what[0] == 1) {
            t->size = (uint32_t)r; t->what[0] = 2;
            t->job[0] = lap_sd_read(t->path, 0, t->ring, HEAD);
            if (t->job[0] < 0) close_with(t, t->job[0]);
            return;
        }
        memcpy(&t->info, t->ring, HEAD);
        if (r != (int)HEAD || memcmp(t->info.magic, "LSTAPE4", 8) || t->info.header != HEAD || t->info.block != BLOCK) { close_with(t, LAP_SD_EINVAL); return; }
        t->blocks = (t->size - HEAD) / BLOCK;
        t->info.name[sizeof(t->info.name) - 1] = t->info.note[sizeof(t->info.note) - 1] = 0;
        t->state = LAP_TAPE_PLAYING; t->what[0] = 0;
    }
    for (unsigned i = 0; i < JOBS; i++) {
        if (t->job[i] < 0) continue;
        const int r = lap_sd_poll(t->job[i]);
        if (r == LAP_SD_PENDING) continue;
        t->job[i] = -1;
        if (r < 0) { t->error = r; t->state = LAP_TAPE_ENDED; return; }
        t->got[i] = r / (int)BLOCK;                     /* blocks in this place */
    }
    while (t->next * LOAD < t->blocks) {
        const unsigned i = t->next % JOBS;
        if (t->job[i] >= 0 || t->got[i] || t->next >= t->done / LOAD + JOBS) break;
        const int job = lap_sd_read(t->path, HEAD + t->next * LOAD * BLOCK, t->ring + HEAD + i * LOAD * BLOCK, LOAD * BLOCK);
        if (job < 0) break;
        t->job[i] = job; t->next++;
    }
}
int lap_tape_get(lap_tape_t *t, int16_t *iq, uint64_t *first)
{
    if (t->state == LAP_TAPE_ENDED) return -1;
    if (t->state != LAP_TAPE_PLAYING) return 0;
    if (t->done >= t->blocks) { t->state = LAP_TAPE_ENDED; return -1; }
    const uint32_t load = t->done / LOAD, i = load % JOBS, k = t->done % LOAD;
    if (!t->got[i] || load >= t->next || t->job[i] >= 0) return 0;
    const uint8_t *b = t->ring + HEAD + (i * LOAD + k) * BLOCK;
    mark_t m;
    memcpy(&m, b, sizeof(m)); b += sizeof(m);
    int16_t of[16];
    for (int c = 0; c < 16; c++) {
        const float v = ((float)c - 7.5f) * m.step;
        of[c] = (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : v);
    }
    const int n = m.pairs > LAP_TAPE_PAIRS ? 0 : m.pairs;
    for (int p = 0; p < n; p++) { iq[2 * p] = of[b[p] >> 4]; iq[2 * p + 1] = of[b[p] & 15]; }
    *first = m.first;
    if (++t->done % LOAD == 0 || (int32_t)(k + 1) >= t->got[i]) t->got[i] = 0;
    return n;
}
void lap_tape_work(lap_tape_t *t)
{
    if (t->state == LAP_TAPE_RECORDING || t->state == LAP_TAPE_CLOSING) write_out(t);
    else if (t->state == LAP_TAPE_OPENING || t->state == LAP_TAPE_PLAYING) read_in(t);
}
void lap_tape_stop(lap_tape_t *t)
{
    if (t->state == LAP_TAPE_RECORDING) t->state = LAP_TAPE_CLOSING;
    else if (t->state != LAP_TAPE_CLOSING && t->state != LAP_TAPE_IDLE) close_with(t, 0);
}
