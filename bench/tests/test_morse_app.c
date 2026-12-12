#include "ls_test.h"
#include "morse_core.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    morse_dec_t d;
    morse_seg_t g;
    uint32_t t;
    ls_rng_t rng;
    float mark, noise;
    char out[256];
    int nout;
} rig_t;

static void rig_init(rig_t *r, float mark, float noise, int thr, int snr, int fixed_wpm)
{
    memset(r, 0, sizeof(*r));
    morse_dec_init(&r->d);
    morse_dec_tune(&r->d, thr, snr, fixed_wpm);
    morse_seg_reset(&r->g);
    ls_rng_seed(&r->rng, 0x4D4F525345ull);
    r->mark = mark;
    r->noise = noise;
    r->t = 1000;
}

static void feed(rig_t *r, int on, int ms)
{
    for (int i = 0; i < ms; i++) {
        const float e = (on ? r->mark : 1.0f) + r->noise * ls_rng_noise(&r->rng);
        const char c = morse_dec_ms(&r->d, e);
        if (c) {
            if (r->nout < (int)sizeof(r->out) - 1) { r->out[r->nout++] = c; r->out[r->nout] = 0; }
            morse_seg_add(&r->g, c, r->t, morse_dec_wpm(&r->d), (int)morse_dec_snr_db(&r->d));
        }
        r->t++;
    }
}

static void send(rig_t *r, const char *text, int wpm)
{
    const int dot = 1200 / wpm;
    for (const char *p = text; *p; p++) {
        if (*p == ' ') { feed(r, 0, 4 * dot); continue; }
        const char *code = morse_code_of(*p);
        LS_CHECK(code != NULL);
        if (!code) continue;
        for (const char *k = code; *k; k++) {
            feed(r, 1, *k == '-' ? 3 * dot : dot);
            feed(r, 0, k[1] ? dot : 3 * dot);
        }
    }
}

LS_CASE(every_letter_digit_and_sign_reads_back_from_its_own_code)
{
    const char *all = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,?/=+-@:()'\"";
    for (const char *p = all; *p; p++) {
        const char *code = morse_code_of(*p);
        LS_CHECK_MSG(code != NULL, "no code for %c", *p);
        if (code) LS_CHECK_MSG(morse_lookup(code) == *p, "%c does not read back from %s", *p, code);
    }
    LS_EQ_STR(morse_code_of('q'), "--.-");
    LS_EQ_STR(morse_code_of('C'), "-.-.");
    LS_CHECK(morse_code_of(' ') == NULL);
    LS_EQ_INT(morse_lookup("........"), 0);
    LS_EQ_INT(morse_lookup(""), 0);
}

LS_CASE(the_tape_spells_a_message_in_code_with_slashes_between_words)
{
    char tape[64];
    LS_EQ_INT(morse_tape("CQ DE", 5, tape, sizeof(tape)), 17);
    LS_EQ_STR(tape, "-.-. --.- / -.. .");
    morse_tape("E*T", 3, tape, sizeof(tape));
    LS_EQ_STR(tape, ". * -");
    LS_EQ_INT(morse_tape("EEE", 3, tape, 4), 3);
    LS_EQ_STR(tape, ". .");
}

LS_CASE(a_clean_call_at_20_wpm_decodes_and_holds_its_speed)
{
    rig_t r;
    rig_init(&r, 20.0f, 0.1f, 55, 10, 0);
    feed(&r, 0, 500);
    send(&r, "CQ CQ DE W1AW", 20);
    feed(&r, 0, 1000);
    morse_msg_t m;
    memset(&m, 0, sizeof(m));
    LS_EQ_INT(morse_seg_take(&r.g, &m), 13);
    LS_EQ_STR(m.text, "CQ CQ DE W1AW");
    LS_EQ_INT(m.wpm, 20);
    LS_CHECK_MSG(m.snr_db >= 18 && m.snr_db <= 32, "snr %d", m.snr_db);
    LS_EQ_INT(morse_dec_wpm(&r.d), 20);
}

LS_CASE(the_decoder_follows_a_slower_fist_and_a_fixed_speed_stays_put)
{
    rig_t r;
    rig_init(&r, 20.0f, 0.1f, 55, 10, 8);
    feed(&r, 0, 500);
    send(&r, "TEST TEST", 8);
    feed(&r, 0, 2000);
    morse_msg_t m;
    LS_CHECK(morse_seg_take(&r.g, &m) > 0);
    LS_EQ_STR(m.text, "TEST TEST");
    LS_EQ_INT(morse_dec_wpm(&r.d), 8);
    LS_EQ_INT(m.wpm, 8);

    rig_init(&r, 20.0f, 0.1f, 55, 10, 0);
    feed(&r, 0, 500);
    send(&r, "PARIS PARIS PARIS", 12);
    feed(&r, 0, 2000);
    LS_CHECK(morse_seg_take(&r.g, &m) > 0);
    LS_EQ_STR(m.text, "PARIS PARIS PARIS");
    LS_CHECK_MSG(morse_dec_wpm(&r.d) >= 11 && morse_dec_wpm(&r.d) <= 13, "wpm %d", morse_dec_wpm(&r.d));
}

LS_CASE(min_snr_keeps_a_weak_carrier_out_until_it_is_lowered)
{
    rig_t r;
    rig_init(&r, 2.0f, 0.05f, 55, 10, 0);
    feed(&r, 0, 500);
    send(&r, "SOS", 20);
    feed(&r, 0, 1000);
    LS_CHECK(morse_seg_empty(&r.g));
    LS_CHECK(!r.d.key);

    rig_init(&r, 2.0f, 0.05f, 55, 4, 0);
    feed(&r, 0, 500);
    send(&r, "SOS", 20);
    feed(&r, 0, 1000);
    morse_msg_t m;
    LS_CHECK(morse_seg_take(&r.g, &m) > 0);
    LS_EQ_STR(m.text, "SOS");
}

LS_CASE(a_run_of_dots_with_no_letter_is_heard_as_a_star)
{
    rig_t r;
    rig_init(&r, 20.0f, 0.1f, 55, 10, 0);
    feed(&r, 0, 500);
    for (int i = 0; i < 8; i++) { feed(&r, 1, 60); feed(&r, 0, 60); }
    feed(&r, 0, 600);
    LS_CHECK(strchr(r.out, '*') != NULL);
}

LS_CASE(tune_sets_the_thresholds_and_a_fixed_dot)
{
    morse_dec_t d;
    morse_dec_init(&d);
    LS_NEAR(d.thr_on, 0.55, 1e-6);
    LS_NEAR(d.thr_off, 0.40, 1e-6);
    LS_NEAR(d.snr_min, 3.1623, 1e-3);
    LS_NEAR(d.fixed_dot_ms, 0.0, 1e-9);
    morse_dec_tune(&d, 5, 20, 12);
    LS_NEAR(d.thr_on, 0.20, 1e-6);
    LS_NEAR(d.thr_off, 0.05, 1e-6);
    LS_NEAR(d.snr_min, 10.0, 1e-3);
    LS_NEAR(d.fixed_dot_ms, 100.0, 1e-4);
    LS_NEAR(d.dot_ms, 100.0, 1e-4);
    LS_NEAR(morse_dec_snr_db(&d), 0.0, 1e-9);
}

LS_CASE(a_message_ends_only_after_the_gap_and_never_while_keyed)
{
    rig_t r;
    rig_init(&r, 20.0f, 0.1f, 55, 10, 0);
    feed(&r, 0, 500);
    send(&r, "CQ", 20);
    const uint32_t last = r.g.last_ms;
    LS_CHECK(last > 0);
    feed(&r, 0, 3000);
    LS_CHECK(!morse_seg_due(&r.g, r.t, 4000, false));
    feed(&r, 0, 1100);
    LS_CHECK(r.t - last >= 4000);
    LS_CHECK(morse_seg_due(&r.g, r.t, 4000, false));
    LS_CHECK(!morse_seg_due(&r.g, r.t, 4000, true));

    morse_seg_t g;
    morse_seg_reset(&g);
    LS_CHECK(!morse_seg_due(&g, 999999, 1, false));
}

LS_CASE(spaces_are_dropped_at_the_start_doubled_and_at_the_end)
{
    morse_seg_t g;
    morse_seg_reset(&g);
    LS_CHECK(!morse_seg_add(&g, ' ', 10, 20, 20));
    LS_CHECK(morse_seg_empty(&g));
    LS_CHECK(morse_seg_add(&g, 'H', 20, 20, 30));
    LS_CHECK(morse_seg_add(&g, 'I', 30, 10, 10));
    LS_CHECK(morse_seg_add(&g, ' ', 40, 0, 0));
    LS_CHECK(!morse_seg_add(&g, ' ', 50, 0, 0));
    LS_CHECK(morse_seg_add(&g, 'K', 60, 15, 20));
    LS_CHECK(morse_seg_add(&g, ' ', 70, 0, 0));
    LS_EQ_INT(g.last_ms, 60);
    morse_msg_t m;
    LS_EQ_INT(morse_seg_take(&g, &m), 4);
    LS_EQ_STR(m.text, "HI K");
    LS_EQ_INT(m.len, 4);
    LS_EQ_INT(m.wpm, 15);
    LS_EQ_INT(m.snr_db, 20);
    LS_CHECK(morse_seg_empty(&g));
    LS_EQ_INT(morse_seg_take(&g, &m), 0);
}

LS_CASE(a_long_message_fills_and_must_be_ended_before_more)
{
    morse_seg_t g;
    morse_seg_reset(&g);
    for (int i = 0; i < MORSE_MSG_MAX; i++) LS_CHECK(morse_seg_add(&g, 'E', (uint32_t)i, 20, 20));
    LS_CHECK(morse_seg_full(&g));
    LS_CHECK(!morse_seg_add(&g, 'T', 999, 20, 20));
    LS_CHECK(!morse_seg_add(&g, ' ', 999, 20, 20));
    morse_msg_t m;
    LS_EQ_INT(morse_seg_take(&g, &m), MORSE_MSG_MAX);
    LS_EQ_INT((int)strlen(m.text), MORSE_MSG_MAX);
    LS_CHECK(!morse_seg_full(&g));
}

LS_CASE(the_ring_keeps_the_newest_and_numbers_every_message)
{
    static morse_msg_t store[MORSE_RING_MAX];
    morse_ring_t r;
    morse_ring_init(&r, store, MORSE_RING_MAX);
    LS_CHECK(morse_ring_at(&r, 0) == NULL);
    morse_msg_t m;
    memset(&m, 0, sizeof(m));
    for (int i = 0; i < MORSE_RING_MAX + 6; i++) {
        snprintf(m.text, sizeof(m.text), "MSG %d", i);
        m.len = (uint16_t)strlen(m.text);
        LS_CHECK(morse_ring_push(&r, &m) != NULL);
    }
    LS_EQ_INT(r.count, MORSE_RING_MAX);
    LS_EQ_UINT(r.total, MORSE_RING_MAX + 6);
    LS_EQ_UINT(morse_ring_at(&r, 0)->seq, MORSE_RING_MAX + 5);
    LS_EQ_STR(morse_ring_at(&r, 0)->text, "MSG 69");
    LS_EQ_UINT(morse_ring_at(&r, MORSE_RING_MAX - 1)->seq, 6);
    LS_EQ_STR(morse_ring_at(&r, MORSE_RING_MAX - 1)->text, "MSG 6");
    LS_CHECK(morse_ring_at(&r, MORSE_RING_MAX) == NULL);
    LS_CHECK(morse_ring_at(&r, -1) == NULL);
    morse_ring_clear(&r);
    LS_EQ_INT(r.count, 0);
    LS_CHECK(morse_ring_at(&r, 0) == NULL);
    morse_ring_push(&r, &m);
    LS_EQ_UINT(morse_ring_at(&r, 0)->seq, MORSE_RING_MAX + 6);

    morse_ring_t none;
    morse_ring_init(&none, NULL, 8);
    LS_CHECK(morse_ring_push(&none, &m) == NULL);
    LS_EQ_INT(none.count, 0);
}

static morse_msg_t sample(const char *text, uint64_t hz, int32_t tone)
{
    morse_msg_t m;
    memset(&m, 0, sizeof(m));
    m.year = 2026; m.month = 12; m.day = 11; m.hour = 9; m.minute = 31; m.second = 5;
    m.freq_hz = hz;
    m.tone_hz = tone;
    m.wpm = 18;
    m.snr_db = 22;
    snprintf(m.text, sizeof(m.text), "%s", text);
    m.len = (uint16_t)strlen(m.text);
    return m;
}

LS_CASE(csv_lines_quote_the_text_and_double_its_quotes)
{
    char line[512];
    LS_EQ_INT(morse_csv_header(line, sizeof(line)), 37);
    LS_EQ_STR(line, "time,freq_hz,tone_hz,wpm,snr_db,text\n");
    morse_msg_t m = sample("HI, \"OM\" 73", 7030700u, -700);
    const int n = morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,7030700,-700,18,22,\"HI, \"\"OM\"\" 73\"\n");
    LS_EQ_INT(n, (int)strlen(line));
    m = sample("CQ", 433920000u, 20000);
    morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,433920000,20000,18,22,\"CQ\"\n");
    m = sample("K", 500000u, 0);
    morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,500000,0,18,22,\"K\"\n");
    m = sample("K", 1000000u, 0);
    morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,1000000,0,18,22,\"K\"\n");
    m = sample("K", 10368100000ull, 0);
    morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,10368100000,0,18,22,\"K\"\n");
}

LS_CASE(a_csv_line_that_does_not_fit_is_refused_whole)
{
    char line[64];
    morse_msg_t m = sample("CQ CQ CQ DE W1AW W1AW W1AW K", 7030700u, 700);
    LS_EQ_INT(morse_csv_line(line, 20, &m), -1);
    LS_EQ_INT(morse_csv_line(line, 60, &m), -1);
    morse_msg_t q = sample("\"\"\"\"\"\"\"\"\"\"", 7030700u, 700);
    LS_EQ_INT(morse_csv_line(line, 60, &q), -1);
    char big[MORSE_MSG_MAX * 2 + 96];
    memset(q.text, '"', MORSE_MSG_MAX);
    q.text[MORSE_MSG_MAX] = 0;
    q.len = MORSE_MSG_MAX;
    LS_CHECK(morse_csv_line(big, sizeof(big), &q) > 2 * MORSE_MSG_MAX);
    LS_EQ_INT(morse_csv_header(line, 10), -1);
}

LS_CASE(file_names_carry_the_date_and_minute_or_second)
{
    char p[96];
    LS_CHECK(morse_csv_path(p, sizeof(p), "/sdcard/lakeshark/morse", "morse", 2026, 12, 11, 9, 31, -1) > 0);
    LS_EQ_STR(p, "/sdcard/lakeshark/morse/morse-20261211-0931.csv");
    LS_CHECK(morse_csv_path(p, sizeof(p), "/sdcard/lakeshark/morse", "morse-export", 2026, 1, 2, 23, 4, 5) > 0);
    LS_EQ_STR(p, "/sdcard/lakeshark/morse/morse-export-20260102-230405.csv");
    LS_EQ_INT(morse_csv_path(p, 16, "/sdcard/lakeshark/morse", "morse", 2026, 12, 11, 9, 31, -1), -1);
}

LS_CASE(wrap_breaks_at_spaces_and_splits_a_word_too_long_for_a_line)
{
    int st[8], ct[8];
    const char *a = "CQ CQ DE W1AW K";
    LS_EQ_INT(morse_wrap(a, (int)strlen(a), 8, st, ct, 8), 2);
    LS_EQ_INT(st[0], 0); LS_EQ_INT(ct[0], 8);
    LS_EQ_INT(st[1], 9); LS_EQ_INT(ct[1], 6);
    const char *b = "ABCDEFGHIJ";
    LS_EQ_INT(morse_wrap(b, 10, 4, st, ct, 8), 3);
    LS_EQ_INT(ct[0], 4); LS_EQ_INT(st[2], 8); LS_EQ_INT(ct[2], 2);
    const char *c = "  HI";
    LS_EQ_INT(morse_wrap(c, 4, 10, st, ct, 8), 1);
    LS_EQ_INT(st[0], 2); LS_EQ_INT(ct[0], 2);
    LS_EQ_INT(morse_wrap(b, 10, 1, st, ct, 3), 3);
    LS_EQ_INT(morse_wrap(b, 10, 0, st, ct, 8), 0);
    LS_EQ_INT(morse_wrap("", 0, 8, st, ct, 8), 0);
    const char *d = "AB CD";
    LS_EQ_INT(morse_wrap(d, 5, 5, st, ct, 8), 1);
    LS_EQ_INT(ct[0], 5);
}
