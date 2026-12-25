/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_tape on a pretend card whose jobs finish late and out of order. */
#include "lap_tape.h"
#include "lakeshark_app.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bad;
#define CHECK(x) do { if (!(x)) { bad++; printf("FAILED %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static uint8_t card[40 << 20];
static uint32_t card_len, made;
static struct { int used, write, wait; uint32_t at, len; uint8_t *copy; void *to; int result; } job[4];
static int slow = 1, fail_after = -1;
static int add(int write, uint32_t at, const void *data, void *to, uint32_t len)
{
    CHECK(len <= 65536);
    for (int i = 3; i >= 0; i--) {                      /* the highest place first: never in order */
        if (job[i].used) continue;
        job[i].used = 1; job[i].write = write; job[i].at = at; job[i].len = len; job[i].to = to; job[i].wait = slow + i % 2; job[i].copy = NULL;
        if (write) { job[i].copy = malloc(len); memcpy(job[i].copy, data, len); }
        return i;
    }
    return LAP_SD_EBUSY;
}
static uint32_t ms;
uint32_t lap_millis(void) { return ms; }
static void tick(void)
{
    ms += 10;
    for (int i = 0; i < 4; i++) {
        if (!job[i].used || job[i].wait <= 0 || --job[i].wait) continue;
        if (job[i].write == 1) {
            if (!job[i].at) { made = 1; card_len = 0; }
            CHECK(made);                                /* never written to before it was made */
            if (fail_after >= 0 && job[i].at > (uint32_t)fail_after) { job[i].result = LAP_SD_EIO; continue; }
            memcpy(card + job[i].at, job[i].copy, job[i].len);
            if (job[i].at + job[i].len > card_len) card_len = job[i].at + job[i].len;
            job[i].result = (int)job[i].len;
        } else if (job[i].write == 2) job[i].result = card_len ? (int)card_len : LAP_SD_ENOENT;
        else job[i].result = (int)(job[i].at >= card_len ? 0 : job[i].at + job[i].len > card_len ? card_len - job[i].at : job[i].len);
    }
}
int lap_sd_poll(int i)
{
    if (i < 0 || i > 3 || !job[i].used) return LAP_SD_EINVAL;
    if (job[i].wait > 0) return LAP_SD_PENDING;
    if (!job[i].write && job[i].result > 0) memcpy(job[i].to, card + job[i].at, (size_t)job[i].result);
    free(job[i].copy); job[i].used = 0;
    return job[i].result;
}
static int off_border, parts;                   /* writes that do not start on a 64 KB border, and ones that are less than 64 KB */
int lap_sd_write(const char *p, uint32_t at, const void *d, uint32_t n)
{
    (void)p;
    const int j = add(1, at, d, NULL, n);
    if (j >= 0) { off_border += at % 65536 != 0; parts += n != 65536; }
    return j;
}
int lap_sd_read(const char *p, uint32_t at, void *d, uint32_t n) { (void)p; return add(0, at, NULL, d, n); }
int lap_sd_size(const char *p) { (void)p; return add(2, 0, NULL, NULL, 0); }

static lap_tape_t t;
static uint8_t mem[LAP_TAPE_MEM(16)];
static int16_t in[4096], back[4096];
static void sound(uint32_t n)
{
    uint32_t s = n * 2654435761u + 1;
    for (int i = 0; i < 4096; i++) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; in[i] = (int16_t)(((int)(s % 2001) + (int)(s / 2001 % 2001) + (int)(s / 4004001 % 1001) - 2500) * (n % 7 + 1)); }
}
static uint32_t record(uint32_t blocks, int per_frame, uint32_t hole)
{
    const lap_tape_info_t i = { .rate_hz = 1920000, .hz = 739000000, .tag = 44, .name = "test" };
    CHECK(lap_tape_record(&t, "x.iq4", &i, mem, sizeof(mem)) == 0);
    for (uint32_t b = 0; b < blocks; b++) {
        if (b != hole) { sound(b); lap_tape_put(&t, in, 2048, (uint64_t)b * 2048 + 5000000000ull); }
        if (b % (uint32_t)per_frame == 0) { lap_tape_work(&t); tick(); }
    }
    lap_tape_stop(&t);
    for (int i2 = 0; i2 < 5000 && t.state != LAP_TAPE_IDLE; i2++) { lap_tape_work(&t); tick(); }
    CHECK(t.state == LAP_TAPE_IDLE);
    return t.lost;
}
int main(void)
{
    CHECK(record(1300, 37, 123) == 0 && !t.error);          /* two and a half times round the ring */
    CHECK(card_len == 128 + 1299 * 2064 && t.blocks == 1299);
    CHECK(!off_border && parts == 1);                /* whole pieces on their borders, only the last is short */
    CHECK(lap_tape_play(&t, "x.iq4", mem, LAP_TAPE_MEM(4)) == 0);
    uint32_t n = 0; double err = 0, all = 0;
    for (int f = 0; f < 4000 && t.state != LAP_TAPE_ENDED && t.state != LAP_TAPE_IDLE; f++) {
        lap_tape_work(&t);
        uint64_t first;
        int k, r = 0;
        while (r++ < 38 && (k = lap_tape_get(&t, back, &first)) > 0) {
            const uint32_t b = (uint32_t)((first - 5000000000ull) / 2048);
            CHECK(k == 2048 && b == (n < 123 ? n : n + 1));
            sound(b);
            for (int i = 0; i < 4096; i++) { err += (double)(in[i] - back[i]) * (in[i] - back[i]); all += (double)in[i] * in[i]; }
            n++;
        }
        tick();
    }
    CHECK(t.state == LAP_TAPE_ENDED && n == 1299 && t.info.tag == 44 && !strcmp(t.info.name, "test"));
    printf("tape: 1299 blocks back, noise %.1f dB under the signal\n", 10 * log10(all / err));
    CHECK(10 * log10(all / err) > 15);
    lap_tape_stop(&t); CHECK(t.state == LAP_TAPE_IDLE);
    slow = 60; made = 0;                               /* a card that hardly works: holes, counted, and no crash */
    const uint32_t lost = record(3000, 37, 99999);
    CHECK(lost > 0 && t.blocks + lost == 3000);
    CHECK(t.most > 400 && t.most <= t.room && t.slowest_ms >= 600);     /* the ring was full, a write took 60 ticks */
    slow = 1; made = 0; fail_after = 300000;            /* a card that fills up */
    record(1000, 37, 99999); CHECK(t.error == LAP_SD_EIO);
    fail_after = -1; card_len = 4000; memset(card, 7, 4000);     /* not a tape */
    for (int i = 0; i < 4; i++) if (job[i].used) { while (job[i].wait > 0) tick(); lap_sd_poll(i); }
    CHECK(lap_tape_play(&t, "y", mem, sizeof(mem)) == 0);
    for (int i = 0; i < 20; i++) { lap_tape_work(&t); tick(); }
    CHECK(t.state == LAP_TAPE_IDLE && t.error == LAP_SD_EINVAL);
    printf(bad ? "%d FAILED\n" : "lap_tape: all passed\n", bad);
    return bad != 0;
}
