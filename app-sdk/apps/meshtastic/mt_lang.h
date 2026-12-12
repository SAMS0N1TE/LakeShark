#pragma once
#include "lakeshark_app.h"

typedef enum {
    MT_LANG_UNKNOWN = LAP_LANG_UNKNOWN,
    MT_LANG_EN = LAP_LANG_EN,
    MT_LANG_ES = LAP_LANG_ES,
    MT_LANG_PT = LAP_LANG_PT,
    MT_LANG_FR = LAP_LANG_FR,
    MT_LANG_DE = LAP_LANG_DE,
    MT_LANG_IT = LAP_LANG_IT,
    MT_LANG_NL = LAP_LANG_NL,
    MT_LANG_PL = LAP_LANG_PL,
    MT_LANG_RU = LAP_LANG_RU,
    MT_LANG_UK = LAP_LANG_UK,
    MT_LANG_COUNT = LAP_LANG_COUNT
} mt_lang_t;
#define MT_LANG_FIRST_CARD MT_LANG_PT
#define MT_LANG_BIT(l) LAP_LANG_BIT(l)
#define MT_XLATE_MIN_CONF LAP_XLATE_MIN_CONF

typedef struct {
    const char *en, *es, *category;
} mt_phrase_t;

static inline const char *mt_lang_code(mt_lang_t l) { return lap_xlate_lang_code(l); }
static inline const char *mt_lang_name(mt_lang_t l) { return lap_xlate_lang_name(l); }
static inline mt_lang_t mt_lang_from_code(const char *c) { return (mt_lang_t)lap_xlate_lang_from_code(c); }
static inline mt_lang_t mt_xlate_detect_in(const char *s, unsigned langs, int *conf)
{
    return (mt_lang_t)lap_xlate_detect(s, langs, conf);
}
static inline int mt_xlate_to_en(mt_lang_t l, const char *s, char *out, size_t cap) { return lap_xlate_to_en(l, s, out, cap); }
static inline int mt_xlate_lang_attach(mt_lang_t l, const void *d, size_t n) { return lap_xlate_lang_attach(l, d, n); }
static inline void mt_xlate_lang_detach(mt_lang_t l) { lap_xlate_lang_detach(l); }
static inline int mt_xlate_lang_ready(mt_lang_t l) { return lap_xlate_lang_ready(l); }
static inline int mt_xlate_screen(const char *s, mt_lang_t l, char *out, size_t cap) { return lap_xlate_screen(s, l, out, cap); }
static inline int mt_xlate_needs_screen(const char *s) { return lap_xlate_needs_screen(s); }
static inline int mt_phrase_count(void) { return lap_xlate_phrase_count(); }
static inline const char *mt_phrase_in(int i, mt_lang_t l) { return lap_xlate_phrase(i, l); }
static inline mt_phrase_t mt_phrase(int i)
{
    mt_phrase_t p = { lap_xlate_phrase(i, LAP_LANG_EN), lap_xlate_phrase(i, LAP_LANG_ES), lap_xlate_phrase_category(i) };
    return p;
}
