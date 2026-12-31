/* What is typed into FALLS, and what it keeps. */
#include "ls_test.h"
#include "ls_falls_range.h"
#include <string.h>

LS_CASE(typed_frequencies_are_exact)
{
    uint32_t hz = 0;
    LS_CHECK(ls_fr_parse("446.1", &hz)); LS_EQ_UINT(hz, 446100000);
    LS_CHECK(ls_fr_parse("851.0125", &hz)); LS_EQ_UINT(hz, 851012500);
    LS_CHECK(ls_fr_parse("2483.5", &hz)); LS_EQ_UINT(hz, 2483500000u);
    LS_CHECK(ls_fr_parse(".5", &hz)); LS_EQ_UINT(hz, 500000);
    LS_CHECK(ls_fr_parse("7.", &hz)); LS_EQ_UINT(hz, 7000000);
    LS_CHECK(ls_fr_parse("162.400001", &hz)); LS_EQ_UINT(hz, 162400001);
    LS_CHECK(!ls_fr_parse("", &hz)); LS_CHECK(!ls_fr_parse(".", &hz)); LS_CHECK(!ls_fr_parse("0", &hz));
    LS_CHECK(!ls_fr_parse("1.2.3", &hz)); LS_CHECK(!ls_fr_parse("99999", &hz)); LS_CHECK(!ls_fr_parse("4400000000", &hz));
    LS_CHECK(!ls_fr_parse("1.2345678", &hz));
}

LS_CASE(ranges_read_short)
{
    char t[24];
    ls_fr_text(902000000, 928000000, t, sizeof t); LS_CHECK(!strcmp(t, "902-928"));
    ls_fr_text(2400000000u, 2483500000u, t, sizeof t); LS_CHECK(!strcmp(t, "2400-2483.5"));
    ls_fr_text(446005000, 446200000, t, sizeof t); LS_CHECK(!strcmp(t, "446.005-446.2"));
    ls_fr_short(2400000000u, 2483500000u, 11, t, sizeof t); LS_EQ_STR(t, "2400-2483.5");
    ls_fr_short(2400000000u, 2483500000u, 10, t, sizeof t); LS_EQ_STR(t, "2400-2484");
    ls_fr_short(433050000u, 434790000u, 11, t, sizeof t); LS_EQ_STR(t, "433.1-434.8");
    ls_fr_text(100000000, 110000000, t, sizeof t); LS_CHECK(!strcmp(t, "100-110"));
    ls_fr_span(2400000, t, sizeof t); LS_CHECK(!strcmp(t, "2.4 MHz"));
    ls_fr_span(576000, t, sizeof t); LS_CHECK(!strcmp(t, "576 kHz"));
    ls_fr_span(80000000, t, sizeof t); LS_CHECK(!strcmp(t, "80 MHz"));
}

LS_CASE(saved_ranges)
{
    static ls_fr_store_t s;
    LS_CHECK(!ls_fr_check(&s, 0));
    LS_CHECK(ls_fr_add(&s, 928000000, 902000000, "yard"));       /* typed the wrong way round */
    LS_EQ_UINT(s.range[0].lo, 902000000); LS_EQ_UINT(s.range[0].hi, 928000000);
    LS_CHECK(ls_fr_add(&s, 902000000, 928000000, "home"));       /* the same one, renamed */
    LS_EQ_UINT(s.count, 1); LS_CHECK(!strcmp(s.range[0].name, "home"));
    LS_CHECK(!ls_fr_add(&s, 902000000, 902000000, "none"));
    for (int i = 1; i < LS_FR_SAVED; i++) LS_CHECK(ls_fr_add(&s, 100000000 + i, 200000000, NULL));
    LS_CHECK(!ls_fr_add(&s, 1000, 2000, "one too many"));
    LS_CHECK(LS_FR_SAVED >= 12);
    LS_CHECK(ls_fr_delete(&s, 0)); LS_EQ_UINT(s.count, LS_FR_SAVED - 1); LS_EQ_UINT(s.range[0].lo, 100000001);
    LS_CHECK(!ls_fr_delete(&s, LS_FR_SAVED - 1));
    LS_CHECK(ls_fr_check(&s, sizeof s));
    s.range[2].hi = 0;                                        /* flash that reads back wrong is not a range */
    LS_CHECK(!ls_fr_check(&s, sizeof s)); LS_EQ_UINT(s.count, 0);
}

LS_CASE(bands_split_where_the_users_do)
{
    LS_EQ_UINT(ls_fr_band_of(162400000), ls_fr_band_of(155000000));
    LS_CHECK(ls_fr_band_of(446000000) != ls_fr_band_of(433920000));
    LS_CHECK(ls_fr_band_of(100100000) != ls_fr_band_of(121500000));
    LS_CHECK(ls_fr_band_of(4000000000u) < LS_FR_BANDS);
}
