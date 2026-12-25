/* The byte stream of a W16's `laketv` command: console text, 192-byte
   packets, text again. Fed in every chunk size, so nothing depends on where
   a USB transfer ends. */
#include "ls_test.h"
#include "w16_tv_stream.h"
#include <stdio.h>

static uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t c = ~0u;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static unsigned got, out_of_order;
static uint32_t next_seq;
static void sink(const uint8_t *p, void *ctx)
{
    (void)ctx;
    uint32_t s; memcpy(&s, p + 4, 4);
    if (s != next_seq) out_of_order++;
    next_seq = s + 1;
    got++;
}
static void packet(uint8_t *p, uint32_t seq)
{
    for (int i = 0; i < W16_TV_WIRE; i++) p[i] = (uint8_t)(seq * 31 + (uint32_t)i * 7);
    memcpy(p, "LSTV", 4);
    memcpy(p + 4, &seq, 4);
    const uint32_t c = crc32(p, 188);
    memcpy(p + 188, &c, 4);
}
static uint8_t in[200 * W16_TV_WIRE + 512];
static size_t add(size_t at, const void *p, size_t n) { memcpy(in + at, p, n); return at + n; }
static size_t text(size_t at, const char *s) { return add(at, s, strlen(s)); }
static void run(w16_stream_t *s, size_t n, size_t chunk)
{
    w16_stream_reset(s);
    got = out_of_order = 0; next_seq = 0;
    for (size_t i = 0; i < n; i += chunk) w16_stream_feed(s, in + i, n - i < chunk ? n - i : chunk, crc32, sink, NULL);
}
static const size_t CHUNKS[] = { 1, 3, 64, 191, 193, 512, 1024, 4096 };
#define EACH(c) for (size_t k = 0, c; k < sizeof(CHUNKS) / sizeof(*CHUNKS) && (c = CHUNKS[k], 1); k++)

LS_CASE(every_packet_arrives_whatever_the_chunk_size)
{
    size_t n = text(0, "\r\nlriq> laketv 0\r\nLTV RX915 setup=0\r\n");
    uint8_t p[W16_TV_WIRE];
    for (uint32_t i = 0; i < 200; i++) { packet(p, i); n = add(n, p, sizeof(p)); }
    EACH(c) {
        w16_stream_t s;
        run(&s, n, c);
        LS_CHECK(s.ready && !s.failed && !s.ended);
        LS_EQ_INT((int)got, 200);
        LS_EQ_INT((int)out_of_order, 0);
        LS_EQ_INT((int)s.bad, 0);
    }
}
LS_CASE(the_closing_counts_survive_the_queued_packets)
{
    size_t n = 0;
    uint8_t p[W16_TV_WIRE];
    for (uint32_t i = 0; i < 72; i++) { packet(p, i); n = add(n, p, sizeof(p)); }
    n = text(n, "\r\nLTV err=0 good=900 bad=7 drop=3 sent=897 rearm=2 restore=0\r\nlriq> ");
    EACH(c) {
        static w16_tail_t t;
        char line[128];
        t.n = 0;
        for (size_t i = 0; i < n; i += c) w16_tail_add(&t, in + i, n - i < c ? n - i : c);
        LS_CHECK(w16_tail_line(&t, line, sizeof(line)));
        LS_CHECK(!strcmp(line, "LTV err=0 good=900 bad=7 drop=3 sent=897 rearm=2 restore=0"));
        t.n = 0;
        w16_tail_add(&t, in, W16_TV_WIRE);
        LS_CHECK(!w16_tail_line(&t, line, sizeof(line)));
    }
}
LS_CASE(the_level_is_read_from_the_receivers_own_lines)
{
    size_t n = text(0, "\rlriq> agcrssi 16 30\r\n"
        "agcrssi: t_ms,inst_b0,inst_b1,inst_raw,inst_dbm,field_raw,step,manual,gain_value,match\r\n"
        "agcrssi: 0,105,0,210,-105.0,210,3,0,55,1\r\n"
        "agcrssi: 31,100,1,201,-100.5,201,3,0,55,1\r\n"
        "agcrssi: 62,0,0,0,-0.0,0,3,0,55,1\r\n"               /* no reading: not 0 dBm */
        "agcrssi: 93,111,0,222,-111.0,222,3,0,55,1\r\n");
    const size_t before = n;
    n = text(n, "agcrssi: done error=0 restore=0\r\nlriq> ");
    EACH(c) {
        w16_level_t l;
        memset(&l, 0, sizeof(l));
        for (size_t i = 0; i < before; i += c) w16_level_feed(&l, in + i, before - i < c ? before - i : c);
        LS_CHECK(!l.done);
        w16_level_feed(&l, in + before, n - before);
        LS_CHECK(l.done);
        LS_EQ_INT(l.count, 3);
        LS_EQ_INT(l.lo, -222);
        LS_EQ_INT(l.hi, -201);
        LS_EQ_INT(l.sum, -633);
    }
    LS_EQ_INT((int)w16_tail_count("LTV err=0 good=900 bad=74 drop=3", "bad="), 74);
    LS_EQ_INT((int)w16_tail_count("LTV err=0", "bad="), 0);
}
LS_CASE(a_damaged_packet_costs_only_itself)
{
    size_t n = text(0, "LTV RX915 setup=0\n");
    uint8_t p[W16_TV_WIRE];
    for (uint32_t i = 0; i < 20; i++) {
        packet(p, i);
        if (i == 5) p[100] ^= 1;
        n = add(n, p, i == 9 ? 150 : sizeof(p));       /* one byte wrong, one cut short */
    }
    EACH(c) {
        w16_stream_t s;
        run(&s, n, c);
        LS_EQ_INT((int)got, 18);
        LS_EQ_INT((int)out_of_order, 2);
        LS_EQ_INT((int)s.bad, 2);
    }
}
LS_CASE(the_closing_line_ends_the_stream)
{
    size_t n = text(0, "LTV RX915 setup=0\n");
    uint8_t p[W16_TV_WIRE];
    for (uint32_t i = 0; i < 3; i++) { packet(p, i); n = add(n, p, sizeof(p)); }
    n = text(n, "\nLTV err=0 good=3 bad=0 drop=0 sent=3 rearm=0 restore=0\nlriq> ");
    EACH(c) {
        w16_stream_t s;
        run(&s, n, c);
        LS_EQ_INT((int)got, 3);
        LS_CHECK(s.ended);
    }
}
LS_CASE(a_busy_or_refusing_receiver_is_told_apart_from_silence)
{
    static const struct { const char *t; bool ready, failed; } T[] = {
        { "laketv 0\r\nTV busy\r\nlriq> ", false, true },
        { "laketv 0\r\nLTV RX915 setup=-3\n", false, true },
        { "laketv 0\r\nLTV RX915 setup=", false, false },
        { "I (1234) boot: something else\r\n", false, false },
    };
    for (unsigned i = 0; i < sizeof(T) / sizeof(*T); i++) EACH(c) {
        w16_stream_t s;
        run(&s, text(0, T[i].t), c);
        LS_EQ_INT(s.ready, T[i].ready);
        LS_EQ_INT(s.failed, T[i].failed);
        LS_EQ_INT((int)got, 0);
    }
}
