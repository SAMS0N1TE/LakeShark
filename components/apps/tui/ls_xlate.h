#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int lap_xlate_ready(void);
int lap_xlate_detect(const char *utf8, unsigned langs, int *conf);
int lap_xlate_gist(const char *utf8, unsigned langs, char *out, size_t cap, int *lang);
int lap_xlate_to_en(int lang, const char *utf8, char *out, size_t cap);
int lap_xlate_lang_attach(int lang, const void *data, size_t len);
void lap_xlate_lang_detach(int lang);
int lap_xlate_lang_ready(int lang);
int lap_xlate_screen(const char *utf8, int lang, char *out, size_t cap);
int lap_xlate_needs_screen(const char *utf8);
int lap_xlate_phrase_count(void);
const char *lap_xlate_phrase(int i, int lang);
const char *lap_xlate_phrase_category(int i);
int lap_xlate_category_count(void);
const char *lap_xlate_category(int c);
const char *lap_xlate_lang_code(int lang);
const char *lap_xlate_lang_name(int lang);
int lap_xlate_lang_from_code(const char *code);

#ifdef __cplusplus
}
#endif
