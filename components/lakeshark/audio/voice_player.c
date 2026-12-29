#include "voice_player.h"
#include "voice_small.h"
#include "words/word_reader.h"
#ifdef ESP_PLATFORM
#include "esp_rom_crc.h"
#endif
#include "voice_said.h"

#include "esp_heap_caps.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define VOICE_FILE_MAX (4 * 1024 * 1024)

static struct {
    char     id[VOICE_ID_MAX];          /* empty: no voice open */
    uint32_t size;
    time_t   date;
    bool     bundle, standalone;
} s_open;
static bool s_busy;

void voice_player_rest(void)
{
    voice_said_rest();
    if (s_open.bundle) word_reader_rest();
    voice_small_close();
    memset(&s_open, 0, sizeof(s_open));
}

bool voice_player_ready(void) { return true; }
bool voice_player_free(void) { return !__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE) && !s_open.id[0]; }

/* The file is read whole and closed again. */
static void *whole(const char *path, uint32_t size, voice_sink_fn sink, void *ctx)
{
    uint8_t *all = heap_caps_aligned_alloc(16, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const int fd = all ? open(path, O_RDONLY | O_BINARY) : -1;
    uint32_t got = 0;
    while (fd >= 0 && got < size) {
        if (!sink(NULL, 0, ctx)) break;
        const ssize_t r = read(fd, all + got, size - got < 32768 ? size - got : 32768);
        if (r <= 0) break;
        got += (uint32_t)r;
    }
    if (fd >= 0) close(fd);
    if (got == size && all) return all;
    heap_caps_free(all);
    return NULL;
}

static bool read_style(const char *id, voice_style_t *out)
{
    char path[sizeof(VOICE_PACK_DIR) + VOICE_ID_MAX + 8], text[200];
    snprintf(path, sizeof(path), VOICE_PACK_DIR "/%s.sty", id);
    const int fd = open(path, O_RDONLY | O_BINARY);
    if (fd < 0) return false;
    const ssize_t n = read(fd, text, sizeof(text) - 1);
    close(fd);
    if (n <= 0) return false;
    text[n] = 0;
    return voice_style_read(text, out);
}

static uint32_t checksum(const uint8_t *p, uint32_t len)
{
#ifdef ESP_PLATFORM
    return esp_rom_crc32_le(0, p, len);
#else
    uint32_t crc = ~0u;
    while (len--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xedb88320u & -(crc & 1u));
    }
    return ~crc;
#endif
}

/* LSV1: lengths in little endian, model at 16, name net, words, style,
   then CRC32 of everything before it. Validate before passing out pointers. */
static bool unpack(uint8_t *file, uint32_t len)
{
    uint32_t h[4], crc;
    memcpy(h, file, sizeof(h));
    memcpy(&crc, file + len - 4, 4);
    const uint32_t model = h[1], names = h[2], words = h[3];
    if (memcmp(file, "LSV1", 4) || (model & 15) || (names & 3) ||
        (uint64_t)model + names + words + 20 >= len || checksum(file, len - 4) != crc) goto bad;
    uint8_t *net = file + 16 + model, *list = net + names;
    const char *text = (const char *)(list + words);
    voice_style_t style;
    const uint32_t n = len - 20 - model - names - words;
    if (n > 200 || memchr(text, 0, n) != text + n - 1 || !voice_style_read(text, &style) ||
        !word_reader_bind(list, words, net, names)) goto bad;
    if (!voice_small_open(file + 16, model, file)) {
        word_reader_rest();
        return false;
    }
    voice_small_style(&style);
    return true;
bad:
    heap_caps_free(file);
    return false;
}

static bool open_voice(const char *id, voice_sink_fn sink, void *ctx)
{
    char path[sizeof(VOICE_PACK_DIR) + VOICE_ID_MAX + 8];
    struct stat st;
    voice_style_t style;
    if (!voice_id_ok(id)) return false;
    snprintf(path, sizeof(path), VOICE_PACK_DIR "/%s.lsv", id);
    /* A DATA pack arrives as <id>.bin. It can contain the same LSV1
       payload as a standalone .lsv, or the original developer model. */
    const bool standalone = stat(path, &st) == 0;
    const bool styled = !standalone && read_style(id, &style);
    if (!standalone) snprintf(path, sizeof(path), VOICE_PACK_DIR "/%s.bin", styled ? style.voice : id);
    if ((!standalone && stat(path, &st)) || st.st_size < 1024 || st.st_size > VOICE_FILE_MAX) {
        voice_player_rest();            /* the card is out, or the voice was removed */
        return false;
    }
    /* An update may have put another file there. */
    if (standalone == s_open.standalone && !strcmp(s_open.id, id) &&
        s_open.size == (uint32_t)st.st_size && s_open.date == st.st_mtime) {
        if (!s_open.bundle) voice_small_style(styled ? &style : NULL);
        return true;
    }
    voice_player_rest();
    void *file = whole(path, (uint32_t)st.st_size, sink, ctx);
    if (!file) return false;
    const bool bundle = standalone || !memcmp(file, "LSV1", 4);
    if (bundle) {
        if (!unpack(file, (uint32_t)st.st_size)) return false;
    } else {
        if (!voice_small_open(file, (size_t)st.st_size, file)) return false;
        voice_small_style(styled ? &style : NULL);
    }
    s_open.standalone = standalone;
    s_open.bundle = bundle;
    strcpy(s_open.id, id);
    s_open.size = (uint32_t)st.st_size;
    s_open.date = st.st_mtime;
    return true;
}

voice_say_t voice_player_say(const char *id, const char *text, voice_sink_fn sink, void *ctx, uint32_t *samples)
{
    __atomic_store_n(&s_busy, true, __ATOMIC_RELEASE);
    *samples = 0;
    const voice_say_t r = text && open_voice(id, sink, ctx)
        ? voice_small_say(text, sink, ctx, samples)
        : sink(NULL, 0, ctx) ? VOICE_SAY_NO : VOICE_SAY_STOPPED;
    __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
    return r == VOICE_SAY_NO && *samples ? VOICE_SAY_STOPPED : r;
}
