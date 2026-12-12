#include "mt_xlate.h"
#include <string.h>

static const char *const CODE[MT_LANG_COUNT] = {"", "en", "es", "pt", "fr", "de", "it", "nl", "pl", "ru", "uk"};
static const char *const NAME[MT_LANG_COUNT] = {"", "ENGLISH", "SPANISH", "PORTUGUESE", "FRENCH", "GERMAN",
                                                "ITALIAN", "DUTCH", "POLISH", "RUSSIAN", "UKRAINIAN"};

const char *mt_lang_code(mt_lang_t l) { return (l > 0 && l < MT_LANG_COUNT) ? CODE[l] : ""; }
const char *mt_lang_name(mt_lang_t l) { return (l > 0 && l < MT_LANG_COUNT) ? NAME[l] : ""; }
mt_lang_t mt_lang_from_code(const char *c)
{
    if (!c)
        return MT_LANG_UNKNOWN;
    for (int l = 1; l < MT_LANG_COUNT; l++)
        if (!strcmp(c, CODE[l]))
            return (mt_lang_t)l;
    return MT_LANG_UNKNOWN;
}
