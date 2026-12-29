#include "speech_read.h"
#include "speech_words_data.h"

#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

static EXT_RAM_BSS_ATTR sw_t s_words;
static speech_guess_fn s_guess;
static speech_rules_fn s_rules;

static sw_t *words(void)
{
    if (!s_words.lists) sw_add_mem(&s_words, SPEECH_WORDS, sizeof(SPEECH_WORDS));
    return &s_words;
}

bool speech_read_list(sw_read_fn read, void *ctx, uint32_t bytes)
{
    words()->lists = 1;
    return !read || sw_add(&s_words, read, ctx, bytes);
}
void speech_read_guess(speech_guess_fn guess) { s_guess = guess; }
void speech_read_rules(speech_rules_fn rules) { s_rules = rules; }

static int signs(const char *word, uint8_t said[SW_SAID])
{
    int n = 0;
    if (strpbrk(word, "0123456789")) return 0;      /* speech_text.h writes numbers out; anything else is for the rules */
    if (sw_word(words(), word, said, &n)) return n;
    return s_guess ? s_guess(word, said, SW_SAID) : 0;
}

bool speech_read_word(const char *word, char *ipa, unsigned cap)
{
    uint8_t said[SW_SAID];
    const int n = signs(word, said);
    if (n <= 0 || sw_ipa(said, n, ipa, cap) <= 0) return false;
    /* The list writes the soft t of "ninety" as a d. The small voices learned
       it so; the formant voices would say "ninedy". */
    if (strpbrk(word, "tT") && !strpbrk(word, "dD")) {
        char *d = strstr(ipa, "nd");
        if (d && strncmp(d + 2, "\xCA\x92", 2)) d[1] = 't';         /* strangers has another d */
    }
    return true;
}

static bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '\''; }
static int mark(char c)
{
    switch (c) { case '!': return 4; case ',': return 8; case '.': return 9; case ':': return 10; case ';': return 11; case '?': return 12; default: return 0; }
}

bool speech_read_ids(const char **text, uint8_t *ids, int max, int *out)
{
    const char *p = *text;
    int n = 0;
    bool any = false;
    if (max < SW_SAID + 4) return false;
    ids[n++] = 1;
    while (*p) {
        const int m = mark(*p);
        if (m) {
            if (any && ids[n - 1] < 4 + 9 && ids[n - 1] != 3) { p++; continue; }        /* one mark is enough */
            if (any) ids[n++] = (uint8_t)m;
            p++;
            if (any && (m == 9 || m == 4 || m == 12) && (!*p || *p == ' ')) break;
            continue;
        }
        if (!letter(*p)) { p++; continue; }
        const char *from = p;
        char w[SW_WORD];
        int k = 0;
        for (; letter(*p); p++) if (k < SW_WORD - 1) w[k++] = *p;
        w[k] = 0;
        uint8_t said[SW_SAID];
        int c = signs(w, said);
        if (!c && s_rules) {
            char ipa[192];
            if (s_rules(w, ipa, sizeof(ipa))) c = sw_from_ipa(ipa, said, SW_SAID);
        }
        if (!c) continue;
        if (n + c + 3 > max) { p = from; break; }       /* the rest next time; a word alone always fits */
        if (any) ids[n++] = 3;
        memcpy(ids + n, said, (size_t)c);
        n += c;
        any = true;
    }
    ids[n++] = 2;
    *text = p;
    *out = n;
    return any;
}
