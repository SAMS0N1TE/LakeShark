/* LS_TEST_SOURCES: ${FW}/app-sdk/lib/lap_air_log.c ${APP}/adsb/air_log.c ${APP}/adsb/air_tape.c ${APP}/adsb/mode-s.c ${APP}/adsb/adsb_decode.c ${APP}/adsb/adsb_state.c ${APP}/adsb/uat_decode.c */
/* The air log: what is written comes back, and a replay of it leaves the same
   aircraft as the hour itself did.

   The flights are made up, over the sea west of Africa where 0 N 0 E is, with
   addresses from the block nobody is given. Positions, speeds and names are put
   into real DF17 and UAT frames here and sealed with their real check. */
#include "ls_test.h"
#include "adsb_decode.h"
#include "adsb_state.h"
#include "air_tape.h"
#include "audio_events.h"
#include "esp_timer.h"
#include "event_bus.h"
#include "mode-s.h"
#include "perf.h"
#include "plane_audio.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <direct.h>
#include <dirent.h>

uint32_t mode_s_checksum(unsigned char *msg, int bits);

static int s_events, s_voice;
void ls_time_test_set_synced(bool synced);
void event_bus_publish_contact(evt_kind_t k, const char *app, const evt_contact_t *c) { (void)k; (void)app; (void)c; s_events++; }
void audio_events_publish(audio_evt_kind_t k, uint32_t i, const char *c, bool s) { (void)k; (void)i; (void)c; (void)s; s_voice++; }
plane_category_t plane_classify(uint32_t i, const char *c) { (void)i; (void)c; return PLANE_UNKNOWN; }
void perf_count_msg_good(void) { }
void perf_count_msg_bad(void) { }
void perf_count_burst(void) { }
void perf_mark_good_msg(int64_t n) { (void)n; }
void perf_mark_position(int64_t n) { (void)n; }
void perf_set_mag(int a, int p) { (void)a; (void)p; }
void perf_set_active_count(int n) { (void)n; }
int perf_get_crc_good(void) { return 100; }
int perf_get_crc_err(void) { return 0; }

/* ---- frames -------------------------------------------------------------- */
static void bits(uint8_t *m, int at, int n, uint32_t v)
{
    for (int i = 0; i < n; i++) if (v >> (n - 1 - i) & 1) m[(at + i) / 8] |= (uint8_t)(0x80 >> (at + i) % 8);
}
static void seal(uint8_t *m, int n)
{
    const uint32_t c = mode_s_checksum(m, n * 8);
    m[n - 3] = (uint8_t)(c >> 16); m[n - 2] = (uint8_t)(c >> 8); m[n - 1] = (uint8_t)c;
}
static void head(uint8_t *m, uint32_t icao) { memset(m, 0, 14); m[0] = 0x8D; bits(m, 8, 24, icao); }
static void f_name(uint8_t *m, uint32_t icao, const char *s)
{
    head(m, icao);
    bits(m, 32, 5, 4); bits(m, 37, 3, 3);
    const size_t len = strlen(s);
    for (int i = 0; i < 8; i++) bits(m, 40 + 6 * i, 6, (size_t)i >= len ? 32 : s[i] >= 'A' ? (uint32_t)(s[i] - 'A' + 1) : (uint32_t)s[i]);
    seal(m, 14);
}
static double fmodp(double a, double b) { const double r = fmod(a, b); return r < 0 ? r + b : r; }
static void f_pos(uint8_t *m, uint32_t icao, double lat, double lon, int alt, int odd)
{
    const double dlat = 360.0 / (60 - odd);
    const uint32_t yz = (uint32_t)floor(131072 * fmodp(lat, dlat) / dlat + .5);
    const double dlon = 360.0 / (59 - odd);          /* under 10.47 degrees there are 59 zones */
    const uint32_t xz = (uint32_t)floor(131072 * fmodp(lon, dlon) / dlon + .5);
    const uint32_t n = (uint32_t)(alt + 1000) / 25;
    head(m, icao);
    bits(m, 32, 5, 11);
    bits(m, 40, 12, (n >> 4) << 5 | 16 | (n & 15));
    bits(m, 53, 1, (uint32_t)odd);
    bits(m, 54, 17, yz & 131071); bits(m, 71, 17, xz & 131071);
    seal(m, 14);
}
static void f_speed(uint8_t *m, uint32_t icao, int ew, int ns, int fpm)
{
    head(m, icao);
    bits(m, 32, 5, 19); bits(m, 37, 3, 1);
    bits(m, 45, 1, ew < 0); bits(m, 46, 10, (uint32_t)abs(ew) + 1);
    bits(m, 56, 1, ns < 0); bits(m, 57, 10, (uint32_t)abs(ns) + 1);
    bits(m, 68, 1, fpm < 0); bits(m, 69, 9, (uint32_t)abs(fpm) / 64 + 1);
    seal(m, 14);
}
static void f_identity(uint8_t *m, uint32_t icao)       /* DF5, its address under the parity */
{
    memset(m, 0, 14);
    m[0] = 5 << 3; m[2] = 0x0A; m[3] = 0xAA;
    const uint32_t c = mode_s_checksum(m, 56) ^ icao;
    m[4] = (uint8_t)(c >> 16); m[5] = (uint8_t)(c >> 8); m[6] = (uint8_t)c;
}
static void on_978(uint32_t addr, double lat, double lon, int alt)
{
    uint8_t p[34] = {0}, wire[48];
    uat_fix_t fix;
    p[0] = 1 << 3;
    p[1] = (uint8_t)(addr >> 16); p[2] = (uint8_t)(addr >> 8); p[3] = (uint8_t)addr;
    const uint32_t y = (uint32_t)(int32_t)lround(lat * 16777216.0 / 360) & 0x7FFFFF, x = (uint32_t)(int32_t)lround(lon * 16777216.0 / 360) & 0xFFFFFF;
    bits(p, 32, 23, y); bits(p, 55, 24, x);
    bits(p, 80, 12, (uint32_t)(alt + 1000) / 25 + 1);
    bits(p, 92, 4, 8);
    LS_CHECK(uat_rs_encode(p, 34, wire));
    int fixed = 0;
    LS_CHECK(uat_frame_decode(wire, 48, &fix, &fixed));
    adsb_decode_on_uat(&fix);
}

#define A1 0xF00001u
#define A2 0xF00002u
#define A3 0xF00003u

/* One second of the made-up sky; the writing task's second is at its end. */
static void second_of(int s, bool tape)
{
    uint8_t m[14];
    const double t = s / 3600.0;
    f_pos(m, A1, 1.0 + 480 * t / 60, 2.0, 35000, s & 1);
    adsb_on_frame(m, 14, -715 - s % 7);
    f_speed(m, A1, 0, 480, 0);
    ls_shim_time_advance(100000);
    adsb_on_frame(m, 14, -702);
    f_pos(m, A2, -1.0, 3.0 - 250 * t / 60, 9000 + s * 20, s & 1);
    ls_shim_time_advance(100000);
    if (s % 5 == 2) m[8] ^= 4;                  /* one bit off, repaired */
    adsb_on_frame(m, 14, ADSB_RSSI_NONE);
    f_speed(m, A2, -250, 0, 1216);
    adsb_on_frame(m, 14, -880);
    if (s % 5 == 0) { f_name(m, A1, "TEST01"); adsb_on_frame(m, 14, -700); f_name(m, A2, "TEST02"); adsb_on_frame(m, 14, -905); }
    if (s % 4 == 1) { f_identity(m, A1); adsb_on_frame(m, 7, -711); }
    ls_shim_time_advance(100000);
    on_978(A3, 0.5, 2.5 + 90 * t / 60, 3500);
    ls_shim_time_advance(700000);
    if (tape) air_tape_tick(esp_timer_get_time(), false);
    adsb_periodic_age(esp_timer_get_time());
}

typedef struct { adsb_aircraft_t a; int squawk, trail; } row_t;
static int table(row_t *out)
{
    int n = 0;
    adsb_trail_pt_t t[ADSB_TRAIL_N];
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        const adsb_aircraft_t *a = adsb_state_get(i);
        if (!a->active) continue;
        out[n] = (row_t){ *a, adsb_state_squawk(i), adsb_state_trail(i, t, ADSB_TRAIL_N) };
        n++;
    }
    return n;
}
static void same(const row_t *p, const row_t *q)
{
    LS_EQ_UINT(p->a.icao, q->a.icao);
    LS_EQ_STR(p->a.callsign, q->a.callsign);
    LS_EQ_INT(p->a.altitude, q->a.altitude);
    LS_EQ_INT(p->a.velocity, q->a.velocity);
    LS_EQ_INT(p->a.heading, q->a.heading);
    LS_EQ_INT(p->a.vert_rate, q->a.vert_rate);
    LS_EQ_INT(p->a.pos_valid, q->a.pos_valid);
    LS_CHECK(p->a.lat == q->a.lat && p->a.lon == q->a.lon);
    LS_EQ_INT(p->a.good_msg_count, q->a.good_msg_count);
    LS_EQ_INT(p->a.sources, q->a.sources);
    LS_EQ_INT(p->a.mt_df17_pos, q->a.mt_df17_pos);
    LS_EQ_INT(p->squawk, q->squawk);
    LS_EQ_INT(p->trail, q->trail);
}
static void clean(void)
{
    char p[300];
    struct dirent *e;
    DIR *d = opendir(LS_ADSB_LOG_DIR);
    while (d && (e = readdir(d))) if (!strncmp(e->d_name, "air_", 4)) { snprintf(p, sizeof(p), LS_ADSB_LOG_DIR "/%s", e->d_name); remove(p); }
    if (d) closedir(d);
}
static void path_of(char *out, size_t n) { air_tape_status_t s; air_tape_status(&s); snprintf(out, n, LS_ADSB_LOG_DIR "/%s", s.name); }
static void fresh(void) { ls_shim_time_set(50000000); ls_time_test_set_synced(true); s_events = s_voice = 0; adsb_state_set_replay(false); adsb_decode_init(); adsb_decode_tap(air_tape_put); clean(); }

/* Plays the open file to its end; the clock steps 10 ms. Returns the frames. */
static int play(void)
{
    air_frame_t f;
    int n = 0, r;
    int64_t age = esp_timer_get_time() + 1000000;
    while ((r = air_replay_next(esp_timer_get_time(), &f)) >= 0) {
        if (r) { n++; LS_CHECK(air_replay_decode(&f)); continue; }
        ls_shim_time_advance(10000);
        if (esp_timer_get_time() >= age) { adsb_periodic_age(esp_timer_get_time()); age += 1000000; }
    }
    return n;
}

LS_CASE(a_line_comes_back_as_it_was)
{
    air_frame_t f = { .ms = 4294967295u, .level10 = -3, .band = LAP_AIR_BAND_1090, .n = 14 }, g;
    char l[LAP_AIR_LINE_MAX];
    int64_t u = 0;
    for (int i = 0; i < 14; i++) f.data[i] = (uint8_t)(i * 19 + 1);
    LS_CHECK(lap_air_log_line(&f, l, sizeof(l)) > 0);
    LS_CHECK(!strncmp(l, "1090 4294967295 -0.3 01", 23));
    LS_EQ_INT(lap_air_log_read(l, &g, &u), LAP_AIR_LINE_BAD);       /* the '\n' is the caller's to take */
    l[strlen(l) - 1] = 0;
    LS_EQ_INT(lap_air_log_read(l, &g, &u), LAP_AIR_LINE_FRAME);
    LS_CHECK(!memcmp(&f, &g, sizeof(f)));
    f = (air_frame_t){ .ms = 7, .level10 = -182, .band = LAP_AIR_BAND_978, .n = 34, .flags = LAP_AIR_F_DBFS | LAP_AIR_F_REPAIRED };
    int n = lap_air_log_line(&f, l, sizeof(l));
    LS_CHECK(n > 0 && n < LAP_AIR_LINE_MAX);
    l[n - 1] = 0;
    LS_EQ_INT(lap_air_log_read(l, &g, &u), LAP_AIR_LINE_FRAME);
    LS_CHECK(!memcmp(&f, &g, sizeof(f)));
    LS_EQ_INT(lap_air_log_line(&f, l, 40), 0);
    f.n = 9;
    LS_EQ_INT(lap_air_log_line(&f, l, sizeof(l)), 0);
    LS_EQ_INT(lap_air_log_read("T 60000 1766600000", &g, &u), LAP_AIR_LINE_CLOCK);
    LS_EQ_INT(u, 1766600000); LS_EQ_UINT(g.ms, 60000);
    static const char *const BAD[] = { "T 60000", "T x 1", "T 0 92233720368547759", "1090 5", "1090 5 -", "1090 5 - 8D48", "1090 5 - 5D4840D6F8740", "1090 5 - 5D4840D6F8740FF",
        "1090 5 -71 5D4840D6F8740F", "1090 5 -71.5x 5D4840D6F8740F", "1090 5 -71.05 5D4840D6F8740F", "978 5 - 5D4840D6F8740F", "1090 99999999999 - 5D4840D6F8740F", "1090 5 - 5D4840D6F8740F q" };
    for (unsigned i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) LS_EQ_INT(lap_air_log_read(BAD[i], &g, &u), LAP_AIR_LINE_BAD);
    LS_EQ_INT(lap_air_log_read("868 5 - 00", &g, &u), LAP_AIR_LINE_OTHER);
}

LS_CASE(a_replay_leaves_the_same_aircraft)
{
    row_t was[ADSB_MAX_TRACKED], is[ADSB_MAX_TRACKED];
    air_tape_status_t s;
    air_replay_status_t r;
    char path[300];
    fresh();
    air_tape_want(true);
    air_tape_tick(esp_timer_get_time(), false);
    for (int i = 0; i < 180; i++) second_of(i, true);
    const int n = table(was);
    air_tape_want(false);
    air_tape_tick(esp_timer_get_time(), false);
    air_tape_status(&s);
    LS_EQ_INT(n, 3);
    LS_CHECK(!s.open && !s.trouble && !s.dropped && s.frames > 900);
    LS_CHECK(s_events > 0 && s_voice > 0);
    path_of(path, sizeof(path));

    adsb_state_set_replay(true);
    adsb_decode_init();
    ls_shim_time_advance(77000000);
    s_events = s_voice = 0;
    LS_CHECK(air_replay_open(path, esp_timer_get_time()));
    LS_EQ_INT(play(), s.frames);
    LS_EQ_INT(table(is), n);
    for (int i = 0; i < n; i++) same(&was[i], &is[i]);
    LS_CHECK(is[0].squawk != 0);
    LS_CHECK(fabs(is[0].a.lat - (1.0 + 480 * 179 / 3600.0 / 60)) < 0.001 && fabs(is[0].a.lon - 2.0) < 0.001);
    LS_EQ_INT(s_events + s_voice, 0);
    air_replay_status(&r);
    LS_CHECK(r.ended && !r.bad && r.all_ms > 178000 && !r.cut_ms && r.unix_s > 0);
    air_replay_close();
    /* The simulator test runs in a fresh temporary directory. */
    if (getenv("LS_AIR_FIXTURE")) LS_EQ_INT(rename(path, "fixture.log"), 0);
    air_tape_free();
}

LS_CASE(a_repaired_frame_is_kept_as_received)
{
    /* The decoder repairs a bit only for an address it heard clean. The log holds
       the bytes before the repair, so a replay trusts them no more than that. */
    uint8_t good[14], hurt[14], id[14];
    char path[300];
    air_frame_t f;
    fresh();
    air_tape_want(true); air_tape_tick(esp_timer_get_time(), false);
    f_name(good, A1, "TEST01"); memcpy(hurt, good, 14); hurt[9] ^= 1;
    f_identity(id, A1);
    LS_EQ_INT(adsb_on_frame(hurt, 14, -700), ADSB_FRAME_BAD_CRC);
    LS_EQ_INT(adsb_on_frame(good, 14, -700), ADSB_FRAME_OK);
    LS_EQ_INT(adsb_on_frame(hurt, 14, -700), ADSB_FRAME_OK);
    LS_EQ_INT(adsb_on_frame(id, 7, -700), ADSB_FRAME_OK);
    ls_shim_time_advance(1000000);
    air_tape_tick(esp_timer_get_time(), true);
    path_of(path, sizeof(path));
    adsb_state_set_replay(true); adsb_decode_init();
    LS_CHECK(air_replay_open(path, esp_timer_get_time()));
    LS_EQ_INT(air_replay_next(esp_timer_get_time(), &f), 1);
    LS_CHECK(!(f.flags & LAP_AIR_F_REPAIRED) && !memcmp(f.data, good, 14));
    air_frame_t first = f;
    LS_EQ_INT(air_replay_next(esp_timer_get_time(), &f), 1);
    LS_CHECK((f.flags & LAP_AIR_F_REPAIRED) && !memcmp(f.data, hurt, 14));
    LS_CHECK(!air_replay_decode(&f));    /* the clean one not played yet */
    LS_CHECK(air_replay_decode(&first));
    LS_CHECK(air_replay_decode(&f));
    LS_EQ_INT(air_replay_next(esp_timer_get_time(), &f), 1);
    LS_CHECK(f.n == 7 && !memcmp(f.data, id, 7));
    LS_CHECK(air_replay_decode(&f));
    air_replay_close();
}

LS_CASE(a_torn_file_plays_to_its_last_whole_line)
{
    char path[300];
    air_replay_status_t r;
    static char all[400000];
    fresh();
    air_tape_want(true); air_tape_tick(esp_timer_get_time(), false);
    for (int i = 0; i < 30; i++) second_of(i, true);
    air_tape_want(false); air_tape_tick(esp_timer_get_time(), false);
    path_of(path, sizeof(path));
    FILE *f = fopen(path, "rb");
    const size_t n = fread(all, 1, sizeof(all), f);
    fclose(f);
    size_t whole = n;
    for (int cut = 1; cut < 90; cut += 11) {
        whole = n - (size_t)cut;
        f = fopen(path, "wb"); fwrite(all, 1, whole, f); fclose(f);
        int lines = 0;
        for (size_t i = 0; i < whole; i++) lines += all[i] == '\n';
        adsb_state_set_replay(true); adsb_decode_init();
        LS_CHECK(air_replay_open(path, esp_timer_get_time()));
        LS_EQ_INT(play(), lines - 2);                /* the head and the clock */
        air_replay_status(&r);
        LS_CHECK(!r.bad && r.ended);
        air_replay_close();
    }
    /* Rubbish in the middle costs its own line. */
    memcpy(all + n / 2, "%%%%", 4);
    f = fopen(path, "wb"); fwrite(all, 1, n, f); fclose(f);
    adsb_state_set_replay(true); adsb_decode_init();
    LS_CHECK(air_replay_open(path, esp_timer_get_time()));
    (void)play();
    air_replay_status(&r);
    LS_EQ_INT(r.bad, 1);
    air_replay_close();
    LS_CHECK(!air_replay_open(LS_ADSB_LOG_DIR "/air_none.log", esp_timer_get_time()));
    f = fopen(path, "wb"); fputs("# air log 1\nT 0 0\n", f); fclose(f);
    LS_CHECK(!air_replay_open(path, esp_timer_get_time()));
}

LS_CASE(quiet_is_cut_and_a_stretch_can_be_left_out)
{
    char path[] = LS_ADSB_LOG_DIR "/air_900.log";
    air_replay_status_t r;
    air_frame_t g;
    fresh();
    _mkdir(LS_ADSB_LOG_DIR);
    FILE *f = fopen(path, "wb");
    fputs("# air log 1\nT 0 1000\n", f);
    for (int i = 0; i < 10; i++) fprintf(f, "1090 %d - 5D4840D6F8740F\n", i * 1000);
    fputs("T 300000 1300\n", f);
    for (int i = 0; i < 600; i++) fprintf(f, "1090 %d -10.0fs 5D4840D6F8740F\r\n", 300000 + i * 1000);
    fclose(f);
    LS_CHECK(air_replay_open(path, esp_timer_get_time()));
    const int64_t t = esp_timer_get_time();
    for (int n = 0; n < 11;) { if (air_replay_next(esp_timer_get_time(), &g) == 1) n++; else ls_shim_time_advance(10000); }
    LS_NEAR((esp_timer_get_time() - t) / 1e6, 11.0, 0.05);
    air_replay_status(&r);
    LS_NEAR(r.cut_ms, 289000, 20); LS_EQ_UINT(r.at_ms, 300000); LS_EQ_INT(r.unix_s, 1300); LS_EQ_UINT(r.all_ms, 899000);
    air_replay_skip(60000);
    for (int n = 0; n < 1;) { if (air_replay_next(esp_timer_get_time(), &g) == 1) n++; else ls_shim_time_advance(10000); }
    LS_EQ_UINT(g.ms, 360000);
    LS_EQ_INT(g.level10, -100);
    ls_shim_time_advance(990000);
    LS_EQ_INT(air_replay_next(esp_timer_get_time(), &g), 0);
    ls_shim_time_advance(10000);
    LS_EQ_INT(air_replay_next(esp_timer_get_time(), &g), 1);
    air_replay_skip(4000000);
    LS_EQ_INT(air_replay_next(esp_timer_get_time(), &g), -1);
    air_replay_close();
}

LS_CASE(more_frames_than_the_ring_holds_are_counted_and_the_log_goes_on)
{
    air_tape_status_t s;
    air_frame_t f = { .band = LAP_AIR_BAND_1090, .n = 7, .level10 = -500 };
    fresh();
    air_tape_want(true); air_tape_tick(esp_timer_get_time(), false);
    for (int i = 0; i < 1500; i++) air_tape_put(&f, esp_timer_get_time());
    ls_shim_time_advance(1000000); air_tape_tick(esp_timer_get_time(), false);
    air_tape_put(&f, esp_timer_get_time());
    ls_shim_time_advance(1000000); air_tape_tick(esp_timer_get_time(), true);
    air_tape_status(&s);
    LS_EQ_UINT(s.dropped, 476); LS_EQ_UINT(s.frames, 1025); LS_CHECK(!s.trouble);
    air_tape_put(&f, esp_timer_get_time());                       /* closed: nowhere to go, no harm */
}

LS_CASE(a_card_that_goes_away_ends_the_log_with_a_word)
{
    air_tape_status_t s;
    air_frame_t f = { .band = LAP_AIR_BAND_1090, .n = 7, .level10 = -500 };
    char path[300];
    fresh();
    air_tape_want(true); air_tape_tick(esp_timer_get_time(), false);
    path_of(path, sizeof(path));
    remove(path); _mkdir(path);                    /* a folder cannot be written to */
    air_tape_put(&f, esp_timer_get_time());
    ls_shim_time_advance(11000000); air_tape_tick(esp_timer_get_time(), false);
    air_tape_status(&s);
    LS_CHECK(!s.open && !s.wanted && s.trouble);
    _rmdir(path);
    air_tape_want(true); air_tape_status(&s);
    LS_CHECK(!s.trouble);
    air_tape_want(false); air_tape_tick(esp_timer_get_time(), true); air_tape_free();
}

LS_CASE(a_second_recording_never_appends_to_an_existing_log)
{
    fresh();
    air_tape_status_t saved, next;
    air_tape_want(true);
    air_tape_tick(esp_timer_get_time(), false);
    air_tape_status(&saved);
    air_tape_want(false);
    air_tape_tick(esp_timer_get_time(), false);
    air_tape_want(true);
    air_tape_tick(esp_timer_get_time(), false);
    air_tape_status(&next);
    air_tape_want(false);
    air_tape_tick(esp_timer_get_time(), false);
    LS_CHECK(saved.open && next.open && strcmp(saved.name, next.name));
    clean();
}

LS_CASE(without_a_clock_the_files_are_numbered)
{
    air_tape_status_t s;
    fresh();
    ls_time_test_set_synced(false);
    for (int i = 0; i < 2; i++) {
        air_tape_want(true); air_tape_tick(esp_timer_get_time(), false); air_tape_status(&s);
        LS_EQ_STR(s.name, i ? "air_002.log" : "air_001.log");
        air_tape_want(false); air_tape_tick(esp_timer_get_time(), false);
    }
    ls_time_test_set_synced(true);
    clean();
}
