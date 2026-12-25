/* LAKE TV's sound (components/lakeshark/board/tv_sync.inc) against a model
 * player: 16 samples a millisecond out of a ring once started, silence when
 * the ring runs dry. Each 100 ms block arrives over the radio, its picture
 * time comes from the decoder, and the UI loop services the queue every
 * 20-90 ms. Stamps count milliseconds, as on the air.
 *
 * 3.6.0 timed each block to its picture. On the air picture times jump by
 * hundreds of ms whenever a packet is lost (the decoder restarts its pace
 * from the moment it gets going again), so blocks were cut, padded and
 * dropped several times a second, and at volume 70 that crackled (owner
 * 12-20). The first cases here gave every picture a perfectly regular time,
 * which is why they passed. Now the sound must run back to back whatever the
 * pictures do, a lost block must end and start in a fade, and the output is
 * checked sample by sample for steps a listener hears as a click. */
#include "ls_test.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MALLOC_CAP_SPIRAM 0
static void *heap_caps_calloc(size_t n, size_t size, unsigned caps) { (void)caps; return calloc(n, size); }
#define ls_mem_plain(block) (block)
static int64_t s_now_us;
static int64_t esp_timer_get_time(void) { return s_now_us; }
static uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *p, unsigned n)
{
    while (n--) crc = crc * 31u + *p++;
    return crc;
}
#define PANEL_TIMES 64
static bool tv_silent;
static struct { int volume; } tv_knobs = { 100 };
static unsigned tv_period = 100, tv_part, tv_size;
static uint16_t tv_stamp;
static int tv_id;
static uint8_t tv_bits[16];
static uint32_t sound_crc, sound_n;
static float sound_rms;
static void tv_gate(void) {}
static void tv_ungate(void) {}

/* The player. */
#define RING (16000 * 2)
static int16_t s_ring[RING];
static unsigned s_head, s_tail;
static bool s_playing, s_play_now, s_muted;
static unsigned s_dry_ms, s_play_ms, s_dry_run;
static bool audio_is_muted(void) { return s_muted; }
static void audio_out_play_now(void) { s_play_now = true; }
static uint32_t audio_out_ring_avail(void) { return (s_head - s_tail) * 2; }
static void audio_write_mono(const int16_t *p, int n)
{
    for (int i = 0; i < n && s_head - s_tail < RING; i++) s_ring[s_head++ % RING] = p[i];
}

/* The make-up gain: 1x for the runs that read blocks back by value. */
static int s_gain_q8 = 640;
#define SND_GAIN_Q8 s_gain_q8
#include "tv_sync.inc"

static void level_sample(int16_t v, unsigned rate) { (void)v; (void)rate; }
static void audio_begin(void) {}

/* Everything that came out of the speaker, silence included, and when each
 * block's first sample came out (constant-valued blocks only). */
#define OUT_MAX (16 * 40000)
static int16_t s_out[OUT_MAX];
static unsigned s_out_n;
#define BLOCKS 200
static int64_t s_out_ms[BLOCKS + 1];
static bool s_tagged;
/* Block b plays the value TAG + b throughout. The fades only ever scale a
   sample down, so they never make another block's value. */
#define TAG 20000
/* Dry while sound was still coming: the silence after the last block ends
   the run and does not count. */
static unsigned dry_ms(void) { return s_dry_ms - s_dry_run; }

static void player_ms(int64_t ms)
{
    if (!s_playing && s_play_now && s_head != s_tail) { s_playing = true; s_play_now = false; }
    if (!s_playing) return;
    s_play_ms++;
    if (s_head - s_tail < 16) {
        s_dry_ms++;
        for (int i = 0; i < 16 && s_out_n < OUT_MAX; i++) s_out[s_out_n++] = 0;
        if (++s_dry_run >= 400) s_playing = false;
        return;
    }
    s_dry_run = 0;
    for (int i = 0; i < 16; i++) {
        const int v = s_ring[s_tail++ % RING];
        if (s_out_n < OUT_MAX) s_out[s_out_n++] = (int16_t)v;
        if (s_tagged && v > TAG && v <= TAG + BLOCKS && !s_out_ms[v - TAG]) s_out_ms[v - TAG] = ms;
    }
}

static void reset(void)
{
    sync_clear();
    memset(s_out_ms, 0, sizeof(s_out_ms));
    s_head = s_tail = s_out_n = 0;
    s_playing = s_play_now = s_muted = false;
    s_dry_ms = s_play_ms = s_dry_run = 0;
}

static unsigned s_rng = 12345;
static unsigned rnd(unsigned n) { s_rng = s_rng * 1103515245u + 12345u; return (s_rng >> 16) % n; }

/* A click: one sample to the next jumps further than the 440 Hz tone used
 * here ever moves. 4000 at 2.5 times make-up is 10000 out, 1728 a sample;
 * the loud case's limit of 27000 is 4666 a sample. */
static unsigned clicks_over(int step)
{
    unsigned n = 0;
    for (unsigned i = 1; i < s_out_n; i++)
        if (abs(s_out[i] - s_out[i - 1]) > step) n++;
    return n;
}
static unsigned clicks(void) { return clicks_over(4000); }

/* One run. arrive_jitter: ms a block can be late over the radio; air_pictures:
 * picture times like the decoder's on the air; lose / late: one block that
 * never comes, one that comes 400 ms late (0: none); drop_every: pictures
 * that never come. tone: 440 Hz by stamp time instead of the block number. */
typedef struct { int blocks, arrive_jitter, air_pictures, lose, late, drop_every, tone, lose2; } air;
#define TONE 4000

static void run(air a)
{
    reset();
    s_tagged = !a.tone;
    s_gain_q8 = a.tone ? 640 : 256;
    int64_t arrive[BLOCKS + 1], due[BLOCKS + 1];
    int64_t pace = 0;
    for (int k = 1; k <= a.blocks; k++) {
        arrive[k] = k * 100 + 40 + rnd(a.arrive_jitter + 1);
        if (k == a.late) arrive[k] += 400;
        if (a.air_pictures) {
            /* A lost packet restarts the pace from when the decoder gets
               going: 150 ms after a backlog of 0 to 300 ms. */
            if (k == 1 || rnd(6) == 0) pace = arrive[k] + 150 + rnd(300);
            else pace += 100;
            due[k] = pace;
        } else {
            due[k] = k * 100 + 200;
        }
    }
    int k = 1;
    int64_t next_ui = 0;
    const int64_t end = (int64_t)(a.blocks + 8) * 100;
    for (int64_t ms = 0; ms < end; ms++) {
        s_now_us = ms * 1000;
        for (int j = 1; j <= a.blocks; j++) {
            if (arrive[j] != ms || j == a.lose || j == a.lose2) continue;
            timed_audio *b = sync_entry((uint16_t)(j * 100), true);
            LS_CHECK(b != NULL);
            for (int i = 0; i < 1600; i++)
                b->pcm[i] = a.tone ? (int16_t)lrint(a.tone * sin(2 * M_PI * 440.0 * (j * 1600 + i) / 16000.0))
                                   : (int16_t)(TAG + j);
            b->n = 1600;
            if (!(a.drop_every && j > 2 && j % a.drop_every == 0))
                sync_target((uint16_t)(j * 100), due[j] * 1000);
        }
        (void)k;
        if (ms >= next_ui) { sync_service(); next_ui = ms + 20 + rnd(70); }
        player_ms(ms);
    }
}

/* Every block came out exactly 100 ms after the one before: nothing cut,
 * padded or dropped. A block that fades in (the first, and the one after a
 * gap) shows its value 4 ms into itself, so the next one reads 96. */
static void check_back_to_back(int blocks, int skip)
{
    for (int b = 2; b <= blocks; b++) {
        if (b == skip || b - 1 == skip) continue;
        const int64_t want = (b - 1 == 1 || (skip && b - 1 == skip + 1)) ? 96 : 100;
        LS_CHECK(s_out_ms[b] != 0);
        if (s_out_ms[b] - s_out_ms[b - 1] != want)
            printf("    block %d at %lld, %lld after the one before\n", b, (long long)s_out_ms[b],
                   (long long)(s_out_ms[b] - s_out_ms[b - 1]));
        LS_CHECK(s_out_ms[b] - s_out_ms[b - 1] == want);
    }
}

LS_CASE(blocks_play_back_to_back_close_behind_their_pictures)
{
    run((air){ .blocks = 100, .arrive_jitter = 40 });
    LS_CHECK(dry_ms() * 100 <= s_play_ms);
    check_back_to_back(100, 0);
    int worst = 0;
    for (int b = 1; b <= 100; b++) {
        const int err = (int)(s_out_ms[b] - (b * 100 + 200));
        if (abs(err) > abs(worst)) worst = err;
        LS_CHECK(err >= -20 && err <= 130);   /* never ahead; at most about a tenth of a second behind */
    }
    printf("    dry %u of %u ms, worst block %+d ms from its picture\n", dry_ms(), s_play_ms, worst);
}

LS_CASE(a_third_of_the_pictures_dropped_and_the_sound_still_runs_back_to_back)
{
    run((air){ .blocks = 100, .arrive_jitter = 40, .drop_every = 3 });
    LS_CHECK(dry_ms() * 100 <= s_play_ms);
    check_back_to_back(100, 0);
}

LS_CASE(picture_times_that_jump_like_on_the_air_do_not_touch_the_sound)
{
    run((air){ .blocks = 200, .arrive_jitter = 60, .air_pictures = 1, .tone = TONE });
    printf("    dry %u of %u ms, %u clicks, stale %u, gaps %u\n", dry_ms(), s_play_ms, clicks(),
           sync_state->stale, sync_state->concealed);
    LS_CHECK(clicks() == 0);
    LS_CHECK(sync_state->stale == 0);
    LS_CHECK(sync_state->concealed == 0);
    LS_CHECK(dry_ms() * 100 <= s_play_ms);
    run((air){ .blocks = 200, .arrive_jitter = 60, .air_pictures = 1 });
    check_back_to_back(200, 0);
}

LS_CASE(packets_up_to_a_tenth_of_a_second_late_still_play_in_place)
{
    run((air){ .blocks = 200, .arrive_jitter = 110, .air_pictures = 1, .tone = TONE });
    printf("    dry %u of %u ms, %u clicks, stale %u, gaps %u\n", dry_ms(), s_play_ms, clicks(),
           sync_state->stale, sync_state->concealed);
    LS_CHECK(clicks() == 0);
    LS_CHECK(sync_state->stale == 0);
    LS_CHECK(sync_state->concealed == 0);
}

/* The longest run of exact zeros between the first and the last block: a
 * hole a listener hears as a blip in music (one lost block in about a
 * hundred used to leave 100 ms of silence). */
static unsigned longest_hole(void)
{
    unsigned best = 0, run_n = 0, first = 0, last = s_out_n;
    while (first < s_out_n && !s_out[first]) first++;
    while (last > first && !s_out[last - 1]) last--;
    for (unsigned i = first; i < last; i++) {
        run_n = s_out[i] ? 0 : run_n + 1;
        if (run_n > best) best = run_n;
    }
    return best;
}
/* Loudness of the 100 ms that block b's slot covers, against its neighbours. */
static double slot_rms(unsigned from)
{
    double e = 0;
    for (unsigned i = from; i < from + 1600 && i < s_out_n; i++) e += (double)s_out[i] * s_out[i];
    return sqrt(e / 1600);
}

LS_CASE(a_lost_block_is_filled_from_the_sound_before_it_and_the_next_keeps_its_time)
{
    run((air){ .blocks = 100, .arrive_jitter = 40, .air_pictures = 1, .lose = 40, .tone = TONE });
    unsigned start = 0;
    while (start < s_out_n && !s_out[start]) start++;
    const double before = slot_rms(start + 38 * 1600), gap = slot_rms(start + 39 * 1600);
    printf("    %u clicks, gaps %u, longest hole %u samples, lost slot at %.0f%% of the one before\n",
           clicks(), sync_state->concealed, longest_hole(), 100 * gap / before);
    LS_CHECK(clicks() == 0);
    LS_CHECK(sync_state->concealed == 1);
    LS_CHECK(longest_hole() < 16);           /* no silence where block 40 was */
    LS_CHECK(gap > 0.4 * before);            /* filled, fading down, not gone */
    run((air){ .blocks = 100, .arrive_jitter = 40, .air_pictures = 1, .lose = 40 });
    LS_CHECK(s_out_ms[41] - s_out_ms[39] == 204);     /* 200, and 41 crossfades in */
    check_back_to_back(100, 40);
}

LS_CASE(two_lost_blocks_fade_down_without_a_click_and_the_sound_comes_back_on_time)
{
    run((air){ .blocks = 100, .arrive_jitter = 40, .air_pictures = 1, .lose = 40, .lose2 = 41, .tone = TONE });
    printf("    %u clicks, gaps %u, longest hole %u samples\n", clicks(), sync_state->concealed, longest_hole());
    LS_CHECK(clicks() == 0);
    LS_CHECK(sync_state->concealed == 2);
    run((air){ .blocks = 100, .arrive_jitter = 40, .air_pictures = 1, .lose = 40, .lose2 = 41 });
    LS_CHECK(s_out_ms[42] - s_out_ms[39] == 304);
}

/* Music is not a sine: a chord of three bell-like notes that each decay and
 * restart every 250 ms, like the station's own score. */
LS_CASE(a_lost_block_in_music_has_no_click_and_no_hole)
{
    reset();
    s_tagged = false;
    s_gain_q8 = 256;
    int64_t next_ui = 0;
    for (int64_t ms = 0; ms < 9000; ms++) {
        s_now_us = ms * 1000;
        const int b = (int)(ms / 100);
        if (ms % 100 == 40 + (b * 29) % 40 && b >= 1 && b <= 80 && b != 37) {
            timed_audio *e = sync_entry((uint16_t)(b * 100), true);
            for (int i = 0; i < 1600; i++) {
                const double t = (b * 1600 + i) / 16000.0, since = fmod(t, 0.25);
                const double env = exp(-since * 6) * fmin(1, since / 0.004);
                e->pcm[i] = (int16_t)lrint(3000 * env * (sin(2 * M_PI * 523.25 * t) + sin(2 * M_PI * 659.25 * t)
                                                         + sin(2 * M_PI * 783.99 * t)));
            }
            e->n = 1600;
        }
        if (ms >= next_ui) { sync_service(); next_ui = ms + 20 + rnd(70); }
        player_ms(ms);
    }
    printf("    %u big steps, gaps %u, longest hole %u samples\n", clicks_over(6000), sync_state->concealed,
           longest_hole());
    LS_CHECK(sync_state->concealed == 1);
    LS_CHECK(longest_hole() < 16);
    LS_CHECK(clicks_over(6000) == 0);
}

LS_CASE(a_block_far_too_late_is_dropped_without_a_click)
{
    run((air){ .blocks = 100, .arrive_jitter = 40, .air_pictures = 1, .late = 50, .tone = TONE });
    printf("    %u clicks, stale %u, gaps %u\n", clicks(), sync_state->stale, sync_state->concealed);
    LS_CHECK(clicks() == 0);
    LS_CHECK(sync_state->stale == 1);
    run((air){ .blocks = 100, .arrive_jitter = 40, .air_pictures = 1, .late = 50 });
    LS_CHECK(s_out_ms[51] - s_out_ms[49] == 204);     /* 200, and 51 crossfades in */
}

LS_CASE(the_sound_stops_softly_when_the_station_does_and_starts_again)
{
    reset();
    s_tagged = false;
    int64_t next_ui = 0;
    for (int64_t ms = 0; ms < 5000; ms++) {
        s_now_us = ms * 1000;
        const int b = (int)(ms / 100);
        /* Blocks 1-15, then nothing for a second, then 26-40. */
        if (ms % 100 == 50 && ((b >= 1 && b <= 15) || (b >= 26 && b <= 40))) {
            timed_audio *e = sync_entry((uint16_t)(b * 100), true);
            for (int i = 0; i < 1600; i++)
                e->pcm[i] = (int16_t)lrint(TONE * sin(2 * M_PI * 440.0 * (b * 1600 + i) / 16000.0));
            e->n = 1600;
        }
        if (ms >= next_ui) { sync_service(); next_ui = ms + 20 + rnd(70); }
        player_ms(ms);
    }
    printf("    %u clicks, played %u\n", clicks(), sync_state->played);
    LS_CHECK(clicks() == 0);
    LS_CHECK(sync_state->played == 30);
}

LS_CASE(muted_the_clock_runs_and_unmuting_brings_the_sound_back)
{
    reset();
    s_tagged = false;
    int64_t next_ui = 0;
    unsigned before = 0;
    for (int64_t ms = 0; ms < 4000; ms++) {
        s_now_us = ms * 1000;
        s_muted = ms >= 1000 && ms < 2000;
        const int b = (int)(ms / 100);
        if (ms % 100 == 50 && b >= 1) {
            timed_audio *e = sync_entry((uint16_t)(b * 100), true);
            for (int i = 0; i < 1600; i++)
                e->pcm[i] = (int16_t)lrint(TONE * sin(2 * M_PI * 440.0 * (b * 1600 + i) / 16000.0));
            e->n = 1600;
        }
        if (ms == 2000) before = s_head;
        if (ms >= next_ui) { sync_service(); next_ui = ms + 20 + rnd(70); }
        player_ms(ms);
    }
    LS_CHECK(s_head > before + 16 * 1500);   /* sound again after unmuting */
    LS_CHECK(clicks() <= 2);                 /* the mute itself may cut once each way */
}

LS_CASE(loud_blocks_are_held_under_full_scale_without_a_click)
{
    run((air){ .blocks = 60, .arrive_jitter = 40, .tone = 20000 });
    int peak = 0;
    unsigned clipped = 0;
    for (unsigned i = 0; i < s_out_n; i++) {
        if (abs(s_out[i]) > peak) peak = abs(s_out[i]);
        if (abs(s_out[i]) >= 32767) clipped++;
    }
    printf("    peak %d, clipped %u, %u clicks\n", peak, clipped, clicks_over(5000));
    LS_CHECK(peak <= SND_PEAK);
    LS_CHECK(clipped == 0);
    LS_CHECK(clicks_over(5000) == 0);
}

LS_CASE(quiet_sound_gets_the_make_up_and_no_more)
{
    run((air){ .blocks = 60, .arrive_jitter = 40, .tone = 4000 });
    int peak = 0;
    for (unsigned i = 0; i < s_out_n; i++) if (abs(s_out[i]) > peak) peak = abs(s_out[i]);
    printf("    4000 in, peak %d out\n", peak);
    LS_CHECK(peak >= 9900 && peak <= 10001);   /* x2.5, +8 dB */
}

/* What the decoder asks, as each unit arrives: when its sound comes out.
 * Pictures shown then are in step with the sound. */
LS_CASE(pictures_can_follow_the_sound_clock_to_the_millisecond)
{
    reset();
    s_tagged = true;
    s_gain_q8 = 256;
    int64_t told[61] = { 0 };
    int64_t next_ui = 0;
    for (int64_t ms = 0; ms < 7000; ms++) {
        s_now_us = ms * 1000;
        const int b = (int)(ms / 100);
        if (ms % 100 == 40 + (b * 37) % 60 && b >= 1 && b <= 60) {
            timed_audio *e = sync_entry((uint16_t)(b * 100), true);
            for (int i = 0; i < 1600; i++) e->pcm[i] = (int16_t)(TAG + b);
            e->n = 1600;
            told[b] = sync_heard_at((uint16_t)(b * 100));
        }
        if (ms >= next_ui) { sync_service(); next_ui = ms + 20 + rnd(70); }
        player_ms(ms);
    }
    int worst = 0, asked = 0;
    for (int b = 3; b <= 60; b++) {
        if (!told[b]) continue;
        asked++;
        const int err = (int)(told[b] / 1000 - s_out_ms[b]);
        if (abs(err) > abs(worst)) worst = err;
    }
    printf("    %d blocks asked, worst %+d ms between the time told and the sound\n", asked, worst);
    LS_CHECK(asked >= 55);
    LS_CHECK(abs(worst) <= 2);
}
