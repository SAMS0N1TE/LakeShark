/* The store of said sentences (audio/voice_said.c), host. argv[1] is its file. */
#include "voice_said.h"
#include "esp_heap_caps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t heap_now, heap_top;
static int bad;
#define CHECK(x) do { if (!(x)) { bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)

static int16_t wave(uint64_t key, int i) { return (int16_t)((uint32_t)(key * 2654435761u + (uint32_t)i * 40503u) >> 7); }
/* As voice_small.c does it: 1 came from the store and is right, 0 was made, -1 is wrong. */
static uint64_t name(uint64_t k) { return k * 0x9E3779B97F4A7C15ull; }
static int say(uint64_t k, int n)
{
    const uint64_t key = name(k);
    int16_t p[320];
    const int have = voice_said_find(key);
    if (have) {
        if (have != n) return -1;
        for (int at = 0; at < n; at += 320) {
            const int m = n - at < 320 ? n - at : 320;
            if (!voice_said_read(at, p, m)) return at ? -1 : 0;
            for (int i = 0; i < m; i++) if (p[i] != wave(key, at + i)) return -1;
        }
        return 1;
    }
    voice_said_begin(key);
    for (int at = 0; at < n; at += 160) {
        const int m = n - at < 160 ? n - at : 160;
        for (int i = 0; i < m; i++) p[i] = wave(key, at + i);
        voice_said_add(p, m);
    }
    voice_said_end(true);
    return 0;
}
static long size_of(const char *f) { FILE *h = fopen(f, "rb"); if (!h) return -1; fseek(h, 0, SEEK_END); const long n = ftell(h); fclose(h); return n; }

int main(int c, char **v)
{
    const char *file = v[1]; (void)c;
    remove(file);
    /* Once is not kept, twice is, from memory first and then from the card. */
    CHECK(say(1, 16000) == 0); voice_said_rest(); CHECK(size_of(file) == -1);
    CHECK(say(1, 16000) == 0); CHECK(say(1, 16000) == 1);
    voice_said_rest(); CHECK(heap_now == 0);
    CHECK(say(1, 16000) == 1); CHECK(say(1, 16000) == 1); voice_said_rest();
    /* Not whole, too long, more than the memory holds. */
    voice_said_begin(name(2)); CHECK(voice_said_begin(name(2))); voice_said_add((int16_t[4]){ 0 }, 4); voice_said_end(false);
    CHECK(voice_said_find(name(2)) == 0);
    CHECK(say(3, VOICE_SAID_MAX + 1) == 0); CHECK(say(3, VOICE_SAID_MAX + 1) == 0); CHECK(voice_said_find(name(3)) == 0);
    for (int r = 0; r < 2; r++) for (int k = 10; k < 14; k++) CHECK(say((uint64_t)k, 100000) == 0);
    CHECK(say(10, 100000) == 1); CHECK(say(11, 100000) == 1); CHECK(say(12, 100000) == 0);
    voice_said_rest(); CHECK(heap_now == 0);
    CHECK(say(10, 100000) == 1); CHECK(say(1, 16000) == 1);
    /* 200 more: the file keeps its size, the last 64 used are there, 1 is because it is used all the time. */
    for (int k = 100; k < 300; k++) {
        CHECK(say((uint64_t)k, 700 + k) == 0); CHECK(say((uint64_t)k, 700 + k) == 0); voice_said_rest();
        CHECK(say(1, 16000) == 1);
    }
    voice_said_rest();
    CHECK(size_of(file) <= 4096 + (long)VOICE_SAID_PLACES * VOICE_SAID_MAX * 2);
    int left = 0; for (int k = 100; k < 300; k++) { const int r = voice_said_find(name((uint64_t)k)); left += r != 0; if (r) CHECK(r == 700 + k); }
    CHECK(left == VOICE_SAID_PLACES - 1); CHECK(voice_said_find(name(299))); CHECK(!voice_said_find(name(100)));
    voice_said_rest();
    /* The file is cut while in use: what is missing is made again, never noise. */
    CHECK(say(299, 999) == 1);
    voice_said_rest();
    { FILE *h = fopen(file, "r+b"); char x[64]; memset(x, 0xA5, 64); fwrite(x, 1, 64, h); fclose(h); }
    CHECK(say(299, 999) == 0); CHECK(say(299, 999) == 1); voice_said_rest(); CHECK(say(299, 999) == 1);
    voice_said_rest(); CHECK(heap_now == 0);
    printf("%s, most memory %zu\n", bad ? "FAILED" : "ok", heap_top);
    return bad != 0;
}
