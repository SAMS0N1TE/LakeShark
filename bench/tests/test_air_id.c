/* Registrations read as addresses, and which two entries are one aircraft. */
#include "ls_test.h"
#include "apps/adsb/ls_air_id.h"
#include <string.h>

LS_CASE(us_registrations_and_their_addresses)
{
    static const struct { const char *reg; uint32_t icao; } AT[] = {
        { "N1", 0xA00001 }, { "N1A", 0xA00002 }, { "N1AA", 0xA00003 }, { "N1AZ", 0xA0001A }, { "N1B", 0xA0001B },
        { "N1ZZ", 0xA00259 }, { "N10", 0xA0025A }, { "N99999", 0xADF7C7 },
    };
    char b[9];
    for (int i = 0; i < (int)(sizeof(AT) / sizeof(AT[0])); i++) {
        LS_CHECK_MSG(ls_air_icao_of(AT[i].reg) == AT[i].icao, "%s is %06lX", AT[i].reg, (unsigned long)ls_air_icao_of(AT[i].reg));
        LS_CHECK(ls_air_reg_of(AT[i].icao, b, sizeof(b)) && !strcmp(b, AT[i].reg));
    }
    for (uint32_t a = 0xA00001; a <= 0xADF7C7; a++)
        if (!ls_air_reg_of(a, b, sizeof(b)) || ls_air_icao_of(b) != a) { LS_CHECK_MSG(false, "%06lX came back as %s", (unsigned long)a, b); break; }
    LS_CHECK(!ls_air_reg_of(0xA00000, b, sizeof(b)) && !ls_air_reg_of(0xADF7C8, b, sizeof(b)));
    static const char *const NOT[] = { "", "N", "N0", "N01", "N1I", "N1O", "N123456", "N1234AB", "N12A4", "D-ABCD", "G-ABCD", "NABC" };
    for (int i = 0; i < (int)(sizeof(NOT) / sizeof(NOT[0])); i++) LS_CHECK_MSG(!ls_air_icao_of(NOT[i]), "%s has one", NOT[i]);
}

LS_CASE(the_address_decides)
{
    const ls_air_id_t a = { 0xA061D9, "N12345", "ZQ1" }, other = { 0xA061DA, "N12345", "ZQ1" }, tail = { 0, "N12345", "" }, flight = { 0, "", "ZQ1" }, none = { 0 };
    LS_CHECK(ls_air_icao_of("N12345") == 0xA061D9);
    LS_CHECK(ls_air_same(&a, &a) && ls_air_same(&a, &tail) && ls_air_same(&tail, &a));
    LS_CHECK(!ls_air_same(&a, &other) && !ls_air_same(&a, &flight) && !ls_air_same(&flight, &flight) && !ls_air_same(&none, &none));
}
