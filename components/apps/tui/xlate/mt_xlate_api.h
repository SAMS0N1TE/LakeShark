#pragma once
#include "mt_xlate.h"

typedef struct {
    mt_lang_t (*detect_in)(const char *in, unsigned langs, int *conf);
    int (*to_en)(mt_lang_t from, const char *in, char *out, size_t cap);
    int (*incoming_in)(const char *in, unsigned langs, char *out, size_t cap, mt_lang_t *lang);
    int (*lang_attach)(mt_lang_t lang, const void *data, size_t len);
    void (*lang_detach)(mt_lang_t lang);
    int (*lang_ready)(mt_lang_t lang);
    int (*screen)(const char *in, mt_lang_t lang, char *out, size_t cap);
    int (*needs_screen)(const char *in);
    int (*phrase_count)(void);
    mt_phrase_t (*phrase)(int i);
    const char *(*phrase_in)(int i, mt_lang_t lang);
    int (*category_count)(void);
    const char *(*category)(int c);
} mt_xlate_api_t;

const mt_xlate_api_t *mt_xlate_api(void);
