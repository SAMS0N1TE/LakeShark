/* What the clear reading makes of text written for a screen. */
#include "ls_test.h"
#include "speech_text.h"

static const char *say(const char *in)
{
    static char out[600];
    speech_text(in, out, sizeof(out));
    return out;
}
#define SAYS(in, want) LS_EQ_STR(say(in), want)

LS_CASE(frequencies_are_read_digit_by_digit)
{
    SAYS("433.920 MHz", "four three three point nine two zero megahertz");
    SAYS("Listening on 1090 MHz", "listening on one zero nine zero megahertz");
    SAYS("315.000 MHz", "three one five megahertz");
    SAYS("27.185MHz", "two seven point one eight five megahertz");
    SAYS("Tuned to 162.550", "tuned to one six two point five five zero");
    SAYS("7074 kHz USB", "seven zero seven four kilohertz upper side band");
    SAYS("USB drive", "u s b drive");
}

LS_CASE(units_follow_their_number)
{
    SAYS("-62 dBm", "minus sixty two d b m");
    SAYS("1 mi, 0.4 mi, 850 ft", "one mile, zero point four miles, eight hundred fifty feet");
    SAYS("72\xC2\xB0" "F, 30.12 inHg", "seventy two degrees, thirty point one two inches");
    SAYS("15%", "fifteen percent");
    SAYS("8500 feet", "eight thousand five hundred feet");
    SAYS("1,250 ft", "one thousand two hundred fifty feet");
    SAYS("3-5 min left", "three to five minutes left");
    SAYS("5 in the morning", "five in the morning");
    SAYS("Timer done. 10 min.", "timer done. ten minutes.");
}

LS_CASE(times_read_like_times)
{
    SAYS("until 9:45 PM", "until nine forty five p m");
    SAYS("until 11:00 PM.", "until eleven p m.");
    SAYS("9:05am", "nine oh five ay m");
    SAYS("It is 07:05.", "it is seven oh five.");
    SAYS("at 18:00", "at eighteen hundred");
    SAYS("at 6:00", "at six o'clock");
    SAYS("99:99", "ninety nine ninety nine");
}

LS_CASE(call_signs_use_the_alphabet)
{
    SAYS("N123AB", "november one two three alfa bravo");
    SAYS("KD2ABC de W4KLM", "kilo delta two alfa bravo charlie de whiskey four kilo lima mike");
    SAYS("C4FM", "c four f m");
    SAYS("P25", "p twenty five");
}

LS_CASE(codes_and_bearings_are_digits)
{
    SAYS("Squawk 7700", "squawk seven seven zero zero");
    SAYS("bearing 270\xC2\xB0", "bearing two seven zero degrees");
    SAYS("Talkgroup 40312", "talkgroup four zero three one two");
    SAYS("Update 3.7.0", "update three point seven point zero");
}

LS_CASE(compass_and_short_forms)
{
    SAYS("Wind NW 15 mph", "wind north west fifteen miles per hour");
    SAYS("1 mi N of Hwy 27", "one mile north of highway twenty seven");
    SAYS("EMS Ops 2", "e m s ops two");
    SAYS("PD Dispatch", "p d dispatch");
    SAYS("Lake Co Fire", "lake county fire");
    SAYS("A D S B", "ay d s b");
    SAYS("A train", "a train");
    SAYS("don't u know", "don't you know");
    SAYS("HELP ME", "help me");
}

LS_CASE(what_cannot_be_said_is_left_out)
{
    SAYS("\xF0\x9F\x98\x80 hi \xF0\x9F\x98\x80", "hi");
    SAYS("", "");
    SAYS(" ... ", "");
    SAYS(":) - ?", "");
}

/* Pieces fit their buffer, end at a word, and lose nothing. */
LS_CASE(long_text_comes_in_pieces)
{
    const char *in = "154.430 MHz 154.430 MHz 154.430 MHz 154.430 MHz 154.430 MHz 9:45 PM KD2ABC. Second one";
    char whole[600], got[600] = "", part[64];
    speech_text(in, whole, sizeof(whole));
    int n = 0;
    for (const char *p = in; speech_text_next(&p, part, sizeof(part)); n++) {
        LS_CHECK(strlen(part) < sizeof(part));
        if (got[0]) strcat(got, " ");
        strcat(got, part);
        LS_CHECK(n < 50);
        if (n >= 50) break;
    }
    LS_EQ_STR(got, whole);
    LS_CHECK(n > 4);
}

LS_CASE(long_numbers_keep_every_digit)
{
    char in[401], part[64];
    memset(in, '7', sizeof(in)-1);
    in[sizeof(in)-1] = 0;
    const char *p = in;
    int total = 0;
    while (speech_text_next(&p, part, sizeof(part))) {
        for (const char *q = part; *q; ) {
            LS_CHECK(!strncmp(q, "seven", 5));
            if (strncmp(q, "seven", 5)) return;
            total++;
            q += 5;
            if (*q == ' ') ++q;
        }
    }
    LS_CHECK(total == 400);
    LS_CHECK(!*p);
}

/* Anything at all: no overrun, always an end. */
LS_CASE(noise_ends)
{
    unsigned r = 1;
    static const char set[] = "09:.,-+/%#'\"()AaNnZzMHzpm \xC2\xB0&@!?";
    for (int t = 0; t < 20000; t++) {
        char in[80], part[40];
        size_t len = 0;
        while (len < sizeof(in) - 1) {
            r = r * 1103515245u + 12345u;
            if ((r >> 16) % 60 == 0) break;
            in[len++] = set[(r >> 16) % (sizeof(set) - 1)];
        }
        in[len] = 0;
        int n = 0;
        for (const char *p = in; speech_text_next(&p, part, sizeof(part)); n++) {
            LS_CHECK(strlen(part) < sizeof(part));
            if (n > 200) { ls_fail(__FILE__, __LINE__, "no end: [%s]", in); return; }
        }
    }
}
