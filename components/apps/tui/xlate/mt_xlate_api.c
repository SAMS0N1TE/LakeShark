#include "mt_xlate_api.h"

static const mt_xlate_api_t API = {
    mt_xlate_detect_in, mt_xlate_to_en,      mt_xlate_incoming_in, mt_xlate_lang_attach,      mt_xlate_lang_detach,
    mt_xlate_lang_ready, mt_xlate_screen,    mt_xlate_needs_screen, mt_phrase_count,          mt_phrase,
    mt_phrase_in,        mt_phrase_category_count, mt_phrase_category,
};

const mt_xlate_api_t *mt_xlate_api(void) { return &API; }
