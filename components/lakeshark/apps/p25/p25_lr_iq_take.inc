/* `dmr iq arm`: the LR2021 stream around a DMR call, kept in PSRAM and then
   written to the card as it came - 125 kS/s, 16-bit I and Q - so one call
   on the air can be decoded any number of ways on the bench. Armed, the
   last seconds go round in a ring; voice in either slot keeps what is there
   and fills the rest. The card is written afterwards, not alongside. */
#include <sys/stat.h>
#include <unistd.h>
#include "rec_state.h"
#define LR_TAKE_SEC 500000u              /* bytes in a second             */
#define LR_TAKE_PRE (2u * LR_TAKE_SEC)   /* kept from before the voice    */
#define LR_TAKE_MIN (3u * LR_TAKE_SEC)   /* a stream cut shorter: again   */
/* The buffer belongs to the receiver's task while ARMED, FILLING or DROP, and
   to whoever moved the state to SAVING until it says something else. DROP is a
   stop asked for from the console: the receiver gives the memory back at its
   next block, because it may be writing into it at this moment. */
enum { LR_TAKE_IDLE, LR_TAKE_ARMED, LR_TAKE_FILLING, LR_TAKE_SAVING, LR_TAKE_DROP };
static uint8_t *s_take;
static size_t s_take_cap, s_take_pos, s_take_have, s_take_looked;
static atomic_uint s_take_state, s_take_left;
static unsigned s_take_looks;
static uint32_t s_take_hz, s_take_fix, s_take_voice;
static char s_take_note[128] = "nothing taken yet";

static void p25_lr_take_restart(void)
{
    s_take_pos = s_take_have = s_take_looked = 0;
    s_take_looks = 0;
}
static bool p25_lr_take_move(unsigned from, unsigned to)
{
    return atomic_compare_exchange_strong(&s_take_state, &from, to);
}
/* Up to 6 MB, so it is not kept for a next time. Only in SAVING. */
static void p25_lr_take_free(void)
{
    heap_caps_free(s_take);
    s_take = NULL;
    s_take_cap = 0;
    p25_lr_take_restart();
    atomic_store(&s_take_state, LR_TAKE_IDLE);
}
static void p25_lr_take_save(void *arg)
{
    (void)arg;
    char path[160];
    struct stat st;
    unsigned n = 1;
    mkdir(rec_dir(), 0775);
    do snprintf(path, sizeof(path), "%s/DMRIQ_%lu_%03u.raw", rec_dir(),
                (unsigned long)s_take_hz, n);
    while (!stat(path, &st) && ++n < 1000);
    size_t at = (s_take_pos + s_take_cap - s_take_have) % s_take_cap, left = s_take_have;
    FILE *f = n < 1000 ? fopen(path, "wb") : NULL;
    /* Straight from PSRAM the card driver copies a sector at a time. */
    uint8_t *step = heap_caps_malloc(8192, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (f) setvbuf(f, NULL, _IONBF, 0);
    bool ok = f != NULL && step != NULL;
    while (ok && left) {
        size_t some = left < 8192 ? left : 8192;
        if (some > s_take_cap - at) some = s_take_cap - at;
        memcpy(step, s_take + at, some);
        ok = fwrite(step, 1, some, f) == some;
        at = (at + some) % s_take_cap;
        left -= some;
        vTaskDelay(1);
    }
    heap_caps_free(step);
    if (f && fclose(f)) ok = false;
    if (f && !ok) unlink(path);
    snprintf(s_take_note, sizeof(s_take_note), ok ? "saved %s, %lu bytes, fix=%lu"
             : "could not write %s (%lu bytes, fix=%lu)", path,
             (unsigned long)s_take_have, (unsigned long)s_take_fix);
    unsigned more = atomic_load(&s_take_left);
    /* A stop during the write has set it to 0 and must not be undone. */
    while (more && !atomic_compare_exchange_weak(&s_take_left, &more, more - 1)) { }
    if (ok && more > 1) {
        p25_lr_take_restart();
        atomic_store(&s_take_state, LR_TAKE_ARMED);
    } else p25_lr_take_free();
    vTaskDelete(NULL);
}
static void p25_lr_take_done(void)
{
    if (!p25_lr_take_move(LR_TAKE_FILLING, LR_TAKE_SAVING)) return;
    s_take_hz = s_radio_freq_hz;
    s_take_fix = dmr_watch_fix() | (P25.lr_narrow_filter ? 4u : 0u);
    if (xTaskCreatePinnedToCore(p25_lr_take_save, "lr_iq_take", 4096, NULL, 1, NULL, 0) != pdPASS) {
        snprintf(s_take_note, sizeof(s_take_note), "no memory for the writer");
        p25_lr_take_free();
    }
}
static void p25_lr_take_feed(const lr2021_iq_block *b)
{
    const unsigned state = atomic_load(&s_take_state);
    if (state == LR_TAKE_DROP && p25_lr_take_move(LR_TAKE_DROP, LR_TAKE_SAVING)) { p25_lr_take_free(); return; }
    if (state != LR_TAKE_ARMED && state != LR_TAKE_FILLING) return;
    size_t n = b->bytes;
    if (state == LR_TAKE_FILLING && n > s_take_cap - s_take_have) n = s_take_cap - s_take_have;
    size_t first = s_take_cap - s_take_pos;
    if (first > n) first = n;
    memcpy(s_take + s_take_pos, b->data, first);
    memcpy(s_take, b->data + first, n - first);
    s_take_pos = (s_take_pos + n) % s_take_cap;
    s_take_have += n;
    if (state == LR_TAKE_FILLING) {
        if (s_take_have == s_take_cap) p25_lr_take_done();
        return;
    }
    if (s_take_have > LR_TAKE_PRE) s_take_have = LR_TAKE_PRE;
    /* The watcher's state is a locked copy: a look eight times a second.
       Five bursts counted out from a voice sync inside one second is a
       superframe; a sync in noise loses its count after two. Whether the
       channel ever says whose call it is does not come into it. */
    if ((s_take_looked += n) < LR_TAKE_SEC / 8) return;
    s_take_looked = 0;
    static EXT_RAM_BSS_ATTR dmr_watch_t w;
    if (!dmr_watch_get(&w)) return;
    if (s_take_looks++ % 8 == 0 || w.voice_bursts < s_take_voice) s_take_voice = w.voice_bursts;
    if (w.voice_bursts - s_take_voice >= 5) (void)p25_lr_take_move(LR_TAKE_ARMED, LR_TAKE_FILLING);
}
/* The stream broke or moved: what is held must stay one unbroken run. */
static void p25_lr_take_gap(void)
{
    const unsigned state = atomic_load(&s_take_state);
    if (state == LR_TAKE_DROP && p25_lr_take_move(LR_TAKE_DROP, LR_TAKE_SAVING)) { p25_lr_take_free(); return; }
    if (state == LR_TAKE_FILLING && s_take_have >= LR_TAKE_MIN) { p25_lr_take_done(); return; }
    if (state != LR_TAKE_ARMED && state != LR_TAKE_FILLING) return;
    p25_lr_take_restart();
    (void)p25_lr_take_move(LR_TAKE_FILLING, LR_TAKE_ARMED);
}
int p25_lr_iq_take_command(int argc, char **argv)
{
    static const char *const names[] = { "idle", "armed", "filling", "saving", "stopping" };
    /* With no stream there is no next block to give the memory back. */
    if (!P25.lr_iq_active && p25_lr_take_move(LR_TAKE_DROP, LR_TAKE_SAVING)) p25_lr_take_free();
    unsigned state = atomic_load(&s_take_state);
    /* `now` does not wait for a voice: whatever is on the channel. */
    const bool now = argc >= 1 && !strcmp(argv[0], "now");
    if (now || (argc >= 1 && !strcmp(argv[0], "arm"))) {
        const int takes = !now && argc >= 2 ? atoi(argv[1]) : 1;
        if (takes < 1 || takes > 9) { puts("usage: dmr iq [arm [1-9] | now | stop]"); return 1; }
        if (state != LR_TAKE_IDLE) { printf("DMRIQ busy: %s\n", names[state]); return 1; }
        for (unsigned sec = 12; !s_take && sec >= 6; sec -= 3) {
            s_take_cap = sec * LR_TAKE_SEC;
            s_take = heap_caps_malloc(s_take_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (!s_take) { s_take_cap = 0; puts("DMRIQ no memory"); return 1; }
        p25_lr_take_restart();
        atomic_store(&s_take_left, (unsigned)takes);
        atomic_store(&s_take_state, state = now ? LR_TAKE_FILLING : LR_TAKE_ARMED);
    } else if (argc >= 1 && !strcmp(argv[0], "stop")) {
        atomic_store(&s_take_left, 0);
        if (p25_lr_take_move(LR_TAKE_ARMED, LR_TAKE_DROP) || p25_lr_take_move(LR_TAKE_FILLING, LR_TAKE_DROP)) {
            if (!P25.lr_iq_active && p25_lr_take_move(LR_TAKE_DROP, LR_TAKE_SAVING)) p25_lr_take_free();
        }
        state = atomic_load(&s_take_state);
    }
    printf("DMRIQ %s takes_left=%u seconds=%u held=%lu last: %s\n", names[state],
           atomic_load(&s_take_left), (unsigned)(s_take_cap / LR_TAKE_SEC),
           (unsigned long)s_take_have, s_take_note);
    return 0;
}
