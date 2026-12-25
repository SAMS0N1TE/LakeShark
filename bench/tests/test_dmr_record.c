/* LS_TEST_SOURCES: ${DMR_WATCH_VOICE_SRCS} ${APP}/dmr/dmr_app.c
 *                  audio/call_archive.c audio/call_recorder.c audio/call_store.c
 *                  fixtures/dmr_gen.c fixtures/nxdn_ambe_fx.cpp
 *
 * DMR calls into the call archive, end to end: bursts in as symbols, the
 * watcher, the vocoder and dmr_app's slot choice and archive feed, and the
 * archive writer pumped after every burst the way its task would run. The
 * promise under test is the one the DMR screen makes: a clear call is kept,
 * and nothing of an encrypted one - or of voice that nothing has identified -
 * ever reaches the card, not even as a temporary file. The single exception
 * is a call a Basic Privacy key descrambled, and only with the operator's
 * own switch on. */

#include "ls_test.h"

#include "ambe_vcw.h"
#include "call_archive.h"
#include "dmr.h"
#include "dmr_app.h"
#include "dmr_gen.h"
#include "dmr_listen.h"
#include "dmr_voice.h"
#include "dmr_watch.h"
#include "esp_timer.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#define make_dir(p) mkdir(p, 0775)
#endif

/* fixtures/nxdn_ambe_fx.cpp - OP25's AMBE+2 encoder. */
void nxdn_fx_encode_vcw(const int b[9], uint8_t vf[36]);

static const uint8_t BS_VOICE[6] = { 0x75, 0x5F, 0xD7, 0xDF, 0x75, 0xF7 };
static const uint8_t BS_DATA [6] = { 0xDF, 0xF5, 0x7D, 0x75, 0xDF, 0x5D };
static const uint8_t CACH[2][3] = { {0x80, 0x02, 0x02}, {0x88, 0x00, 0x20} };
#define CC 5
#define TG 9u
#define SRC 2621441u

/* --------------------------------------------------------------- card --- */

bool call_archive_card_space(uint64_t *total, uint64_t *free)
{
    *total = 8000000000ULL;
    *free = 7000000000ULL;
    return true;
}

static char s_root[128];

static unsigned files_under(const char *dir)
{
    unsigned n = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) n += files_under(path);
        else n++;
    }
    closedir(d);
    return n;
}

static void remove_under(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { remove_under(path); rmdir(path); }
        else remove(path);
    }
    closedir(d);
}

/* The most files that were on the card at any one pump since the last
   reset - a recording that is opened and then thrown away still counts. */
static unsigned s_most_files;

static void pump(void)
{
    while (call_archive_test_pump(s_root)) {
        const unsigned n = files_under(s_root);
        if (n > s_most_files) s_most_files = n;
    }
    const unsigned n = files_under(s_root);
    if (n > s_most_files) s_most_files = n;
}

static void archive_start(void)
{
    if (!s_root[0]) {
        snprintf(s_root, sizeof(s_root), "dmr-record-test-%lu", (unsigned long)getpid());
        LS_EQ_INT(make_dir(s_root), 0);
    }
    call_archive_init();
    LS_CHECK(call_archive_ready());
    call_archive_set_option(CALL_OPT_MIN_MS, 0);     /* any write at all counts */
    call_archive_set_option(CALL_OPT_FILTER, 0);
    call_archive_set_option(CALL_OPT_DMR, 1);
    pump();
    s_most_files = files_under(s_root);
}

/* ------------------------------------------------------------ the air --- */

static void feed_bits(const uint8_t *bits, unsigned n_bits)
{
    for (unsigned i = 0; i + 1 < n_bits; i += 2) {
        const int hi = (bits[i >> 3] >> (7u - (i & 7u))) & 1u;
        const int lo = (bits[(i + 1) >> 3] >> (7u - ((i + 1) & 7u))) & 1u;
        const int sym = !hi ? (lo ? 3600 : 1200) : (lo ? -3600 : -1200);
        dmr_watch_symbol(sym, 0, 2400, -2400);
    }
}

/* One burst on the air, then what the receive loop and the writer task do
   in the 30 ms it took. */
static void slot_burst(unsigned slot, const uint8_t burst[33])
{
    feed_bits(CACH[slot - 1], 24);
    feed_bits(burst, DMR_BURST_BITS);
    ls_shim_time_advance(30000);
    dmr_app_tick();
    pump();
}

static void idle_burst(unsigned slot)
{
    uint8_t block[12] = {0}, b[33];
    dmr_gen_data_burst(b, BS_DATA, CC, 9, block);
    slot_burst(slot, b);
}

static void lc9_of(uint32_t dst, uint32_t src, uint8_t opts, uint8_t lc9[9])
{
    dmr_lc_t lc;
    memset(&lc, 0, sizeof(lc));
    lc.flco = DMR_FLCO_GROUP_VOICE;
    lc.destination = dst;
    lc.source = src;
    lc.service_options = opts;
    dmr_lc_pack(&lc, lc9);
}

static void lc_burst(uint8_t dt, const uint8_t lc9[9])
{
    uint8_t block[12], b[33];
    dmr_gen_lc_signed(lc9, dt, block);
    dmr_gen_data_burst(b, BS_DATA, CC, dt, block);
    slot_burst(1, b);
    idle_burst(2);
}

/* Valid AMBE+2 codewords for random parameters. That is also what a
   keystreamed frame looks like: the FEC goes on after the encryption, so
   the vocoder sees a clean frame of nonsense. */
static unsigned s_seed = 1;
static void codewords(uint8_t frames[3][9])
{
    ls_rng_t rng;
    ls_rng_seed(&rng, 9100u + s_seed++);
    for (unsigned f = 0; f < 3; f++) {
        uint8_t vf[36];
        int b[9], e0, e1;
        for (int i = 0; i < 36; i++) vf[i] = (uint8_t)(ls_rng_u32(&rng) >> 30);
        ambe_vcw_decode_dibits(vf, b, &e0, &e1);
        nxdn_fx_encode_vcw(b, vf);
        memset(frames[f], 0, 9);
        for (unsigned k = 0; k < 72u; k++)
            if ((vf[k >> 1] >> ((k & 1u) ? 0u : 1u)) & 1u)
                frames[f][k >> 3] |= (uint8_t)(0x80u >> (k & 7u));
    }
}

/* An EMB word the QR(16,7,6) decoder cannot take: a weak burst. */
static uint16_t broken_emb(uint16_t emb)
{
    static const uint16_t FLIPS[] = { 0x0007, 0x0070, 0x0700, 0x7000, 0x0B01, 0x1C02 };
    for (unsigned i = 0; i < sizeof(FLIPS) / sizeof(FLIPS[0]); i++) {
        uint8_t cc, lcss;
        bool pi;
        const int e = dmr_emb_decode((uint16_t)(emb ^ FLIPS[i]), &cc, &pi, &lcss);
        if (e < 0 || e > 1) return (uint16_t)(emb ^ FLIPS[i]);
    }
    LS_CHECK_MSG(false, "no EMB corruption found that the decoder refuses");
    return emb;
}

/* A voice superframe in slot 1, slot 2 idle. `lc9` NULL sends garbage
   where the embedded LC goes, as a system that encrypts its link control
   does; `weak` makes every EMB unreadable. */
static void superframe(const uint8_t *lc9, bool pi, bool weak)
{
    uint32_t frag[4] = { 0x13579BDFu, 0x2468ACE0u, 0x0F1E2D3Cu, 0x4B5A6978u };
    if (lc9) dmr_emb_lc_encode(lc9, frag);
    static const uint8_t lcss[5] = { DMR_LCSS_FIRST, DMR_LCSS_CONT, DMR_LCSS_CONT,
                                     DMR_LCSS_LAST, DMR_LCSS_SINGLE };
    uint8_t frames[3][9], b[33];
    codewords(frames);
    dmr_gen_voice_burst_ambe(b, BS_VOICE, 0, 0, frames);
    slot_burst(1, b);
    idle_burst(2);
    for (unsigned i = 0; i < 5; i++) {
        uint16_t emb = dmr_emb_encode(CC, pi, lcss[i]);
        if (weak) emb = broken_emb(emb);
        codewords(frames);
        dmr_gen_voice_burst_ambe(b, NULL, emb, i < 4 ? frag[i] : 0, frames);
        slot_burst(1, b);
        idle_burst(2);
    }
}

static void quiet(unsigned frames)
{
    for (unsigned i = 0; i < frames; i++) { idle_burst(1); idle_burst(2); }
}

static void hear_encrypted(bool on)
{
    dmr_listen_t f;
    dmr_listen_init(&f);
    f.hear_encrypted = on;
    dmr_app_set_filter(&f);
}

static void start(void)
{
    archive_start();
    ls_shim_time_set(1000000);
    dmr_watch_reset();
    hear_encrypted(false);
    dmr_app_set_voice(true);
    dmr_app_tick();
    idle_burst(1);
    idle_burst(2);
}

static void finish(void)
{
    dmr_app_set_voice(false);
    hear_encrypted(false);
    dmr_app_tick();
    pump();
}

/* ------------------------------------------------------------- cases --- */

LS_CASE(a_clear_call_is_recorded_with_its_identity)
{
    uint8_t id[9];
    lc9_of(TG, SRC, 0, id);
    start();
    const int before = call_archive_count();

    lc_burst(1, id);
    for (unsigned s = 0; s < 3; s++) superframe(id, false, false);
    lc_burst(2, id);
    quiet(20);
    finish();

    /* The control for every case below: the path does write. */
    LS_EQ_INT(call_archive_count(), before + 1);
    call_entry_t e;
    LS_CHECK(call_archive_entry(0, &e));
    LS_EQ_UINT(e.meta.talkgroup, TG);
    LS_EQ_UINT(e.meta.source, SRC);
    LS_EQ_UINT(e.meta.rate, 8000);
    LS_CHECK_MSG(!e.meta.descrambled, "a clear call was marked as descrambled");
    /* Three superframes are 18 bursts of 60 ms. */
    LS_CHECK_MSG(e.duration_ms >= 900, "only %u ms kept", (unsigned)e.duration_ms);

    /* Defined first, so the runner reaches it last: the card goes. */
    remove_under(s_root);
    rmdir(s_root);
}

LS_CASE(a_call_that_stops_arriving_is_closed)
{
    /* No terminator: the page was left, the receiver stopped feeding DMR,
       or the signal went. The receive loop still ticks, and the call has
       to age out and its file close, not wait for the next call. */
    uint8_t id[9];
    lc9_of(TG, SRC, 0, id);
    start();
    int before = call_archive_count();
    lc_burst(1, id);
    for (unsigned s = 0; s < 2; s++) superframe(id, false, false);
    LS_EQ_UINT(dmr_app_slot(), 1);
    for (unsigned i = 0; i < 30; i++) {           /* 3 s of ticks, no samples */
        ls_shim_time_advance(100000);
        dmr_app_tick();
        pump();
    }
    LS_EQ_UINT(dmr_app_slot(), 0);
    LS_EQ_INT(call_archive_count(), before + 1);
    finish();

    /* A fade just past the call timeout, ended by voice that has not yet
       named itself again. The receive loop's 100 ms choice has not run in
       between, so the burst that finds the call expired is the first word
       the archive hears: what was kept must stay kept, and the nameless
       voice after it must not be added. */
    start();
    before = call_archive_count();
    lc_burst(1, id);
    for (unsigned s = 0; s < 2; s++) superframe(id, false, false);
    LS_EQ_UINT(dmr_app_slot(), 1);
    ls_shim_time_advance(DMR_CALL_TIMEOUT_US + 50000);
    s_most_files = files_under(s_root);
    superframe(NULL, false, false);
    quiet(20);
    LS_EQ_INT(call_archive_count(), before + 1);
    call_entry_t e;
    LS_CHECK(call_archive_entry(0, &e));
    LS_EQ_UINT(e.meta.talkgroup, TG);
    LS_CHECK_MSG(e.duration_ms >= 600, "the call before the fade kept only %u ms",
                 (unsigned)e.duration_ms);
    finish();

    /* And the receive task ending closes it at once. */
    start();
    before = call_archive_count();
    lc_burst(1, id);
    superframe(id, false, false);
    LS_EQ_UINT(dmr_app_slot(), 1);
    dmr_app_stop();
    pump();
    LS_EQ_UINT(dmr_app_slot(), 0);
    LS_EQ_INT(call_archive_count(), before + 1);
    finish();
}

LS_CASE(an_encrypted_call_never_reaches_the_card)
{
    uint8_t id[9];
    lc9_of(TG, SRC, 0x40, id);        /* privacy in the service options */

    for (int hear = 0; hear < 2; hear++) {
        start();
        hear_encrypted(hear != 0);
        const int before = call_archive_count();
        const unsigned files = s_most_files;

        lc_burst(1, id);
        for (unsigned s = 0; s < 3; s++) superframe(id, true, false);
        lc_burst(2, id);
        quiet(20);
        finish();

        LS_CHECK_MSG(s_most_files == files, "hear=%d: %u file(s) appeared on the card",
                     hear, s_most_files - files);
        LS_EQ_INT(call_archive_count(), before);
    }
}

LS_CASE(a_basic_privacy_call_is_kept_only_when_asked_for)
{
    /* The one exception to the case above, and it takes three things at
       once: the noise switch, a key, and the operator saying to keep what
       the key produced. Drop any of them and the promise above holds. */
    uint8_t id[9];
    lc9_of(TG, SRC, 0x40, id);        /* privacy in the service options */

    static const struct {
        bool hear, key, keep, written;
        const char *what;
    } CASES[] = {
        { true,  true,  true,  true,  "a key, heard, and asked for" },
        { true,  true,  false, false, "not asked for" },
        { true,  false, true,  false, "no key" },
        { false, true,  true,  false, "muted" },
    };

    for (unsigned i = 0; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
        start();
        hear_encrypted(CASES[i].hear);
        dmr_voice_set_bp_key(CASES[i].key ? 42u : 0u);
        call_archive_set_option(CALL_OPT_DMR_BP, CASES[i].keep ? 1 : 0);
        const int before = call_archive_count();
        const unsigned files = s_most_files;

        lc_burst(1, id);
        for (unsigned s = 0; s < 3; s++) superframe(id, true, false);
        lc_burst(2, id);
        quiet(20);
        finish();

        if (CASES[i].written) {
            LS_CHECK_MSG(call_archive_count() == before + 1,
                         "%s: the call was not kept", CASES[i].what);
            call_entry_t e;
            LS_CHECK(call_archive_entry(0, &e));
            LS_EQ_UINT(e.meta.talkgroup, TG);
            LS_EQ_UINT(e.meta.source, SRC);
            LS_CHECK_MSG(e.meta.descrambled,
                         "%s: kept without the mark that a key was applied",
                         CASES[i].what);
        } else {
            LS_CHECK_MSG(s_most_files == files, "%s: %u file(s) appeared on the card",
                         CASES[i].what, s_most_files - files);
            LS_CHECK_MSG(call_archive_count() == before,
                         "%s: the call was kept", CASES[i].what);
        }
    }

    /* Back to the standing promise, for whatever case runs next. */
    dmr_voice_set_bp_key(0);
    call_archive_set_option(CALL_OPT_DMR_BP, 0);
}

LS_CASE(voice_that_nothing_has_identified_never_reaches_the_card)
{
    /* A system that encrypts its link control: no header, garbage where the
       embedded LC goes, and EMBs too weak to read the privacy bit from. Only
       the noise switch makes such a slot a candidate at all. A clear call on
       the same slot just before leaves the polarity settled and its call
       object behind, so nothing can lean on either. */
    uint8_t id[9];
    lc9_of(TG, SRC, 0, id);
    start();
    lc_burst(1, id);
    superframe(id, false, false);
    lc_burst(2, id);
    quiet(20);
    pump();
    const int before = call_archive_count();
    LS_CHECK_MSG(before >= 1, "the clear call before it was not recorded");
    s_most_files = files_under(s_root);
    const unsigned files = s_most_files;

    hear_encrypted(true);
    for (unsigned s = 0; s < 4; s++) superframe(NULL, true, true);
    for (unsigned s = 0; s < 4; s++) superframe(NULL, true, false);
    quiet(20);
    finish();

    dmr_watch_t w;
    LS_CHECK(dmr_watch_get(&w));
    /* The four superframes with readable EMBs are followed whole (six bursts
       each); the four with weak EMBs now end after two misses in a row, as
       the flywheel should, so they add only a few. Either way the path was
       exercised, which is what makes the "no file" check below mean
       something. */
    LS_CHECK_MSG(w.voice_bursts >= 4 * 6, "only %u voice bursts were followed",
                 (unsigned)w.voice_bursts);
    LS_CHECK_MSG(s_most_files == files, "%u file(s) of unidentified voice appeared",
                 s_most_files - files);
    LS_EQ_INT(call_archive_count(), before);
}

LS_CASE(a_basic_privacy_call_with_no_readable_identity_is_kept_when_asked_for)
{
    /* What a live encrypted repeater sends: voice followed cleanly and heard
       through the activity fallback, while neither the header nor the
       embedded LC ever passes its check. Nothing names such a call, so the
       operator's three switches are all there is to go by - and with any of
       them off, it stays off the card like other unidentified voice. */
    static const struct {
        bool hear, key, keep, written;
        const char *what;
    } CASES[] = {
        { true,  true,  true,  true,  "a key, heard, and asked for" },
        { true,  true,  false, false, "not asked for" },
        { true,  false, true,  false, "no key" },
        { false, true,  true,  false, "muted" },
    };

    for (unsigned i = 0; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
        start();
        hear_encrypted(CASES[i].hear);
        dmr_voice_set_bp_key(CASES[i].key ? 42u : 0u);
        call_archive_set_option(CALL_OPT_DMR_BP, CASES[i].keep ? 1 : 0);
        const int before = call_archive_count();
        const unsigned files = s_most_files;

        for (unsigned s = 0; s < 6; s++) superframe(NULL, true, false);
        quiet(20);

        dmr_watch_t w;
        LS_CHECK(dmr_watch_get(&w));
        LS_CHECK_MSG(!w.call[0].have_lc, "%s: something named the call", CASES[i].what);
        LS_CHECK_MSG(w.voice_bursts >= 5 * 5, "%s: only %u voice bursts were followed",
                     CASES[i].what, (unsigned)w.voice_bursts);
        /* Closed by the voice stopping, not by the switch going off. */
        LS_CHECK_MSG(!call_archive_busy(), "%s: the file was left open", CASES[i].what);
        finish();

        if (CASES[i].written) {
            LS_CHECK_MSG(call_archive_count() == before + 1,
                         "%s: %d recordings, wanted one", CASES[i].what,
                         call_archive_count() - before);
            call_entry_t e;
            LS_CHECK(call_archive_entry(0, &e));
            LS_EQ_UINT(e.meta.talkgroup, 0);
            LS_EQ_UINT(e.meta.source, 0);
            LS_CHECK_MSG(e.meta.descrambled, "%s: kept without the BP mark", CASES[i].what);
            LS_CHECK_MSG(e.duration_ms >= 1500, "only %u ms kept", (unsigned)e.duration_ms);
        } else {
            LS_CHECK_MSG(s_most_files == files, "%s: %u file(s) appeared on the card",
                         CASES[i].what, s_most_files - files);
            LS_CHECK_MSG(call_archive_count() == before,
                         "%s: the call was kept", CASES[i].what);
        }
    }

    dmr_voice_set_bp_key(0);
    call_archive_set_option(CALL_OPT_DMR_BP, 0);
}

/* A 3.5.4 board's saved options: everything but the DMR switch, which that
   release did not have. */
static bool saved_before_dmr(void *context, int option, int32_t *value)
{
    (void)context;
    static const int32_t SAVED[] = { 1, 1, 700, 30, 0, 0 };
    if (option < 0 || option >= (int)(sizeof(SAVED) / sizeof(SAVED[0]))) return false;
    *value = SAVED[option];
    return true;
}

LS_CASE(nothing_is_heard_or_recorded_until_asked)
{
    /* Defined last so the runner reaches it first, before any case has
       switched anything; every case puts the switches back regardless. */
    LS_CHECK_MSG(!dmr_app_voice(), "DMR voice starts switched on");
    dmr_listen_t f;
    memset(&f, 0xA5, sizeof(f));
    dmr_listen_init(&f);
    LS_CHECK_MSG(!f.hear_encrypted, "a fresh filter asks for encrypted audio");

    /* DMR recording is on out of the box, as P25 and FM are, and a board
       whose settings predate it - opt0..opt5 saved, no opt6 - keeps it on
       rather than reading a key that is not there as off. */
    LS_CHECK_MSG(call_archive_option(CALL_OPT_DMR) == 1,
                 "DMR recording is not on by default, as P25 and FM are");
    /* Keeping what a Basic Privacy key descrambled is the exception, so it
       starts off and an older board's settings leave it off. */
    LS_CHECK_MSG(call_archive_option(CALL_OPT_DMR_BP) == 0,
                 "keeping BP decoded calls is on by default");
    LS_CHECK_MSG(dmr_voice_bp_key() == 0, "a Basic Privacy key is set by default");
    call_archive_test_load_options(saved_before_dmr, NULL);
    LS_EQ_INT(call_archive_option(CALL_OPT_DMR), 1);
    LS_EQ_INT(call_archive_option(CALL_OPT_DMR_BP), 0);
    LS_EQ_INT(call_archive_option(CALL_OPT_MIN_MS), 700);

    archive_start();

    /* A clear call with voice off: decoded and shown, never played or kept. */
    uint8_t id[9];
    lc9_of(TG, SRC, 0, id);
    ls_shim_time_set(1000000);
    dmr_watch_reset();
    dmr_app_set_voice(false);
    const int before = call_archive_count();
    const unsigned files = s_most_files;
    idle_burst(1);
    idle_burst(2);
    lc_burst(1, id);
    superframe(id, false, false);
    lc_burst(2, id);
    quiet(20);
    LS_EQ_UINT(dmr_app_slot(), 0);
    LS_EQ_UINT(s_most_files, files);
    LS_EQ_INT(call_archive_count(), before);
}
