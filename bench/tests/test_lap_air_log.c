#include "ls_test.h"
#include "lap_air_log.h"
#include <string.h>

LS_CASE(whole_air_frames_round_trip_in_exact_space)
{
    const uint8_t sizes[] = {7, 14, 18, 34};
    for (int i = 0; i < 4; ++i) {
        lap_air_frame_t f = {.ms = UINT32_MAX, .level10 = -1234, .n = sizes[i],
                             .band = i < 2 ? LAP_AIR_BAND_1090 : LAP_AIR_BAND_978,
                             .flags = (uint8_t)i}, read = {0};
        memset(f.data, 0xab, f.n);
        char line[LAP_AIR_LINE_MAX];
        int n = lap_air_log_line(&f, line, sizeof line);
        LS_CHECK(n > 0 && n < (int)sizeof line);
        if (n <= 0 || n >= (int)sizeof line) continue;
        LS_EQ_INT(lap_air_log_line(&f, line, (size_t)n), 0);
        LS_EQ_INT(lap_air_log_line(&f, line, (size_t)n + 1), n);
        LS_EQ_INT(line[n-1], '\n');
        line[n-1] = 0;
        LS_EQ_INT(lap_air_log_read(line, &read, NULL), LAP_AIR_LINE_FRAME);
        LS_CHECK(read.ms == f.ms && read.flags == f.flags && read.band == f.band);
        LS_CHECK(read.level10 == f.level10 && read.n == f.n && !memcmp(read.data, f.data, f.n));
    }
}

LS_CASE(reject_extra_text_after_a_carriage_return)
{
    lap_air_frame_t f;
    int64_t t = 0;
    LS_EQ_INT(lap_air_log_read("T 3 123\r", &f, &t), LAP_AIR_LINE_CLOCK);
    LS_CHECK(t == 123 && f.ms == 3);
    LS_EQ_INT(lap_air_log_read("T 3 124\rjunk", &f, &t), LAP_AIR_LINE_BAD);
    LS_EQ_INT(lap_air_log_read("1090 0 - 01020304050607\rjunk", &f, NULL), LAP_AIR_LINE_BAD);
    LS_EQ_INT(lap_air_log_read("1090 0 - 0102030405060", &f, NULL), LAP_AIR_LINE_BAD);
}
