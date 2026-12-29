#include "word_reader.h"
#include "speech_guess.h"
#include "speech_read.h"
#include "../speech_engine.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

static FILE  *s_list;
static void  *s_net;
static size_t s_net_len;
static sg_t  *s_work;
static bool   s_open, s_busy, s_borrowed;
static unsigned s_asked, s_known, s_us, s_most_us;

static void *psram(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
static bool list_read(void *ctx, uint32_t off, void *to, uint32_t n) { return !fseek(ctx, (long)off, SEEK_SET) && fread(to, 1, n, ctx) == n; }
static int guess(const char *word, uint8_t *said, int cap) { return sg_word(s_work, s_net, s_net_len, word, said, cap); }
static long size_of(FILE *f) { return fseek(f, 0, SEEK_END) ? -1 : ftell(f); }

void word_reader_rest(void)
{
    if (s_asked)
        ESP_LOGI("words", "%u words, %u known, %u us each, slowest %u us; list %s, names %s", s_asked, s_known,
                 s_us / s_asked, s_most_us, s_list ? "on the card" : "none", s_net ? "on the card" : "none");
    s_asked = s_known = s_us = s_most_us = 0;
    speech_read_list(NULL, NULL, 0);
    speech_read_guess(NULL);
    if (s_list) fclose(s_list);
    if (!s_borrowed) heap_caps_free(s_net);
    s_borrowed = false;
    heap_caps_free(s_work);
    s_list = NULL;
    s_net = NULL;
    s_work = NULL;
    s_open = false;
}

static bool read_mem(void *ctx, uint32_t off, void *to, uint32_t n)
{
    memcpy(to, (const uint8_t *)ctx + off, n);
    return true;
}

bool word_reader_bind(const void *list, uint32_t bytes, const void *net, uint32_t len)
{
    word_reader_rest();
    uint32_t header[4];
    if (len < sizeof(header)) return false;
    memcpy(header, net, sizeof(header));
    if (header[0] != 0x5347534Cu || header[1] != 1 || header[2] != len ||
        !speech_read_list(read_mem, (void *)list, bytes)) return false;
    if (!(s_work = psram(sizeof(*s_work)))) {
        speech_read_list(NULL, NULL, 0);
        return false;
    }
    s_net = (void *)net;
    s_net_len = len;
    s_borrowed = s_open = true;
    speech_read_guess(guess);
    return true;
}

static void open_files(void)
{
    long n;
    s_open = true;                      /* once in a while is enough when they are missing */
    if ((s_list = fopen(WORD_DIR "/words.lsw", "rb")) &&
        ((n = size_of(s_list)) <= 0 || !speech_read_list(list_read, s_list, (uint32_t)n))) {
        speech_read_list(NULL, NULL, 0);
        fclose(s_list);
        s_list = NULL;
    }
    FILE *f = fopen(WORD_DIR "/names.lsg", "rb");
    if (!f) return;
    if ((n = size_of(f)) > 0 && n < 1024 * 1024 && !fseek(f, 0, SEEK_SET) && (s_net = psram((size_t)n)) &&
        (s_work = psram(sizeof(*s_work))) && fread(s_net, 1, (size_t)n, f) == (size_t)n) {
        s_net_len = (size_t)n;
        speech_read_guess(guess);
    } else {
        heap_caps_free(s_net);
        heap_caps_free(s_work);
        s_net = NULL;
        s_work = NULL;
    }
    fclose(f);
}

bool word_reader_word(const char *word, char *ipa, unsigned cap)
{
    __atomic_store_n(&s_busy, true, __ATOMIC_RELEASE);
    if (!s_open) open_files();
    const int64_t t0 = esp_timer_get_time();
    const bool known = speech_read_word(word, ipa, cap);
    const unsigned us = (unsigned)(esp_timer_get_time() - t0);
    s_asked++;
    s_known += known;
    s_us += us;
    if (us > s_most_us) s_most_us = us;
    __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
    return known;
}
bool word_reader_ids(const char **text, uint8_t *ids, int max, int *n)
{
    __atomic_store_n(&s_busy, true, __ATOMIC_RELEASE);
    if (!s_open) open_files();
    speech_read_rules(speech_engine_rules);
    const bool more = speech_read_ids(text, ids, max, n);
    __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
    return more;
}
void word_reader_want(void) { }
bool word_reader_ready(void) { return true; }
bool word_reader_free(void) { return !__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE) && !s_open; }
