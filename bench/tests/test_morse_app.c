#include "ls_test.h"
#include "morse_core.h"
#include <stdio.h>
#include <string.h>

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

LS_CASE(a_message_ends_only_after_the_gap_and_never_while_keyed)
{
    morse_seg_t g;
    morse_seg_reset(&g);
    LS_CHECK(!morse_seg_due(&g, 999999, 1, false));
    morse_seg_add(&g, 'C', 1000, 20, 20);
    morse_seg_add(&g, 'Q', 1700, 20, 20);
    LS_CHECK(!morse_seg_due(&g, 5600, 4000, false));
    LS_CHECK(morse_seg_due(&g, 5700, 4000, false));
    LS_CHECK(!morse_seg_due(&g, 5700, 4000, true));
}

static const char *call_of(const char *text)
{
    static char out[12];
    morse_call(text, (int)strlen(text), out, sizeof(out));
    return out;
}

/* No call sign in the world begins with Q: these belong to nobody. */
LS_CASE(the_call_is_the_one_behind_de_or_one_that_came_twice)
{
    LS_EQ_STR(call_of("CQ CQ DE Q0XYZ Q0XYZ PSE K"), "Q0XYZ");
    LS_EQ_STR(call_of("Q1ABC Q1ABC DE Q5DEF GM "), "Q5DEF");
    LS_EQ_STR(call_of("Q1ABC Q1ABC K "), "Q1ABC");
    LS_EQ_STR(call_of("DE Q7RPT/R "), "Q7RPT/R");
    LS_EQ_STR(call_of("DE 2Q1XY/P K"), "2Q1XY/P");
    LS_EQ_STR(call_of("Q1ABC GM UR RST 599 "), "");         /* once, and nothing says whose it is */
    LS_EQ_STR(call_of("DE ANN 599 5NN TU E5 "), "");
    LS_EQ_STR(call_of("CQ DE Q1AB"), "");                   /* more may follow */
    LS_EQ_STR(call_of(""), "");
}

LS_CASE(a_doubtful_letter_makes_no_call_and_is_small_in_the_file)
{
    morse_seg_t g;
    morse_seg_reset(&g);
    for (const char *p = "DE Q1ABC DE Q5DEF"; *p; p++) morse_seg_add(&g, (char)(p[0] == 'F' ? *p | MORSE_DOUBT : *p), 10, 20, -3);
    morse_msg_t m;
    LS_EQ_INT(morse_seg_take(&g, &m), 17);
    LS_EQ_STR(m.call, "Q1ABC");
    LS_EQ_INT(m.sure, 92);                                  /* 13 of 14 */
    LS_EQ_INT(m.snr_db, -3);
    char line[128];
    LS_CHECK(morse_csv_line(line, sizeof(line), &m) > 0);
    LS_CHECK_MSG(strstr(line, "\"DE Q1ABC DE Q5DEf\",92,Q1ABC\n") != NULL, "%s", line);
    char tape[128];
    morse_tape(m.text + 16, 1, tape, sizeof(tape));
    LS_EQ_STR(tape, "..-.");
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
    m.sure = 100;
    snprintf(m.text, sizeof(m.text), "%s", text);
    m.len = (uint16_t)strlen(m.text);
    return m;
}

LS_CASE(csv_lines_quote_the_text_and_double_its_quotes)
{
    char line[512];
    LS_EQ_INT(morse_csv_header(line, sizeof(line)), 47);
    LS_EQ_STR(line, "time,freq_hz,tone_hz,wpm,snr_db,text,sure,call\n");
    morse_msg_t m = sample("HI, \"OM\" 73", 7030700u, -700);
    const int n = morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,7030700,-700,18,22,\"HI, \"\"OM\"\" 73\",100,\n");
    LS_EQ_INT(n, (int)strlen(line));
    m = sample("CQ", 433920000u, 20000);
    morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,433920000,20000,18,22,\"CQ\",100,\n");
    m = sample("K", 500000u, 0);
    morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,500000,0,18,22,\"K\",100,\n");
    m = sample("K", 1000000u, 0);
    morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,1000000,0,18,22,\"K\",100,\n");
    m = sample("K", 10368100000ull, 0);
    morse_csv_line(line, sizeof(line), &m);
    LS_EQ_STR(line, "2026-12-11 09:31:05,10368100000,0,18,22,\"K\",100,\n");
}

LS_CASE(a_csv_line_that_does_not_fit_is_refused_whole)
{
    char line[64];
    morse_msg_t m = sample("CQ CQ CQ DE Q1AW Q1AW Q1AW K", 7030700u, 700);
    LS_EQ_INT(morse_csv_line(line, 20, &m), -1);
    LS_EQ_INT(morse_csv_line(line, 60, &m), -1);
    morse_msg_t q = sample("\"\"\"\"\"\"\"\"\"\"", 7030700u, 700);
    LS_EQ_INT(morse_csv_line(line, 60, &q), -1);
    char big[MORSE_MSG_MAX * 2 + 128];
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
    const char *a = "CQ CQ DE Q1AW K";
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
