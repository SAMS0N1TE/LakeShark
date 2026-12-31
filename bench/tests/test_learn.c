/* LEARN's lines and table: what a T-Beam 1W may send, whole, broken, too long
   and in pieces, and a table of a thousand signals. */
#include "ln_core.h"
#include "ls_node_lines.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fails++; printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)

static const char PAGER[] = "{\"v\":1,\"t\":\"sig\",\"seq\":418,\"id\":\"9f31c0aa\",\"hz\":433920000,\"bw\":14000,\"mod\":\"2fsk\",\"bd\":4800,\"dev\":5000,"
    "\"name\":\"POCSAG\",\"conf\":85,\"dbm\":-71,\"max\":-58,\"n\":12,\"ms\":40,\"every\":15000,\"first\":1798685044,\"last\":1798685999,"
    "\"state\":\"known\",\"tune\":\"pager\"}";
static ln_msg_t m;

static void good(void)
{
    CHECK(ln_parse(PAGER, &m) == LN_SIG);
    const ln_row_t *r = &m.row;
    CHECK(r->id == 0x9f31c0aa && r->hz == 433920000 && r->bw == 14000 && r->mod == LN_2FSK && r->bd == 4800 && r->dev == 5000);
    CHECK(!strcmp(r->name, "POCSAG") && r->conf == 85 && r->dbm == -71 && r->max == -58 && r->n == 12 && r->ms == 40 && r->every == 15000);
    CHECK(r->first == 1798685044u && r->last == 1798685999u && r->state == LN_KNOWN && r->tune == LN_T_PAGER && r->seq == 418);
    char out[LN_LINE];
    ln_msg_t again;
    CHECK(ln_format(r, out, sizeof(out)) > 0 && ln_parse(out, &again) == LN_SIG && !memcmp(&again.row, r, sizeof(*r)));
    CHECK(ln_parse("{\"v\":1,\"t\":\"find\",\"id\":\"00000001\",\"hz\":868300000}", &m) == LN_FIND && m.row.dbm == 0 && !(m.row.flags & LN_F_DBM));
    CHECK(ln_parse("{\"v\":1,\"t\":\"finds\",\"n\":9}", &m) == LN_FINDS && m.n == 9);
    CHECK(ln_parse("{\"v\":1,\"t\":\"end\",\"seq\":77,\"more\":1}", &m) == LN_END && m.seq == 77 && m.more);
    CHECK(ln_parse(" { \"v\" : 1 , \"t\" : \"end\" , \"seq\" : 0 , \"more\" : 0 } ", &m) == LN_END && !m.more);
    /* What a later 1W may add is passed over, nested or not. */
    CHECK(ln_parse("{\"v\":1,\"t\":\"sig\",\"id\":\"00000002\",\"x\":{\"a\":[1,2,{\"b\":\"}]\"}]},\"y\":[],\"z\":true,\"q\":null,\"hz\":915000000}", &m) == LN_SIG && m.row.hz == 915000000);
    CHECK(ln_parse("{\"v\":2,\"t\":\"sig\"}", &m) == LN_OTHER && ln_parse("{\"v\":1,\"t\":\"map\"}", &m) == LN_OTHER);
    CHECK(ln_parse("{\"v\":1,\"t\":\"sig\",\"id\":\"00000003\",\"hz\":100000000,\"mod\":\"dsss\",\"tune\":\"tetra\"}", &m) == LN_SIG && m.row.mod == LN_UNKNOWN && m.row.tune == LN_T_NONE);
    /* No clock on the 1W: its seconds since power up are no date. */
    CHECK(ln_parse("{\"v\":1,\"t\":\"sig\",\"id\":\"00000004\",\"hz\":100000000,\"up\":300,\"boot\":7,\"last\":299}", &m) == LN_SIG && !m.row.last);
    /* Hours of the day, an addition to the format. */
    CHECK(ln_parse("{\"v\":1,\"t\":\"sig\",\"id\":\"00000005\",\"hz\":100000000,\"hrs\":\"000001234567899900000001\"}", &m) == LN_SIG && m.hours && m.row.hour[5] == 1 && m.row.hour[14] == 9);
    static const char *const H[] = { "00000123456789990000001", "0000012345678999000000011", "00000123456789990000000x", "" };
    for (int i = 0; i < 4; i++) {
        char t[200];
        snprintf(t, sizeof(t), "{\"v\":1,\"t\":\"sig\",\"id\":\"00000005\",\"hz\":100000000,\"hrs\":\"%s\"}", H[i]);
        CHECK(ln_parse(t, &m) == LN_SIG && !m.hours && !m.row.hour[5]);
    }
    CHECK(ln_parse("{\"v\":1,\"t\":\"end\",\"seq\":7,\"more\":0,\"tab\":\"5f3a01bc\"}", &m) == LN_END && m.tab == 0x5f3a01bcu);
    CHECK(ln_parse("{\"v\":1,\"t\":\"end\",\"seq\":7,\"more\":0,\"tab\":\"xyz\"}", &m) == LN_END && !m.tab);
    /* The longest row there can be still fits a line of the card. */
    ln_row_t big = { .id = ~0u, .hz = ~0u, .bw = ~0u, .bd = ~0u, .dev = ~0u, .span = ~0u, .seq = ~0u, .n = ~0u, .ms = ~0u, .every = ~0u, .n0 = ~0u,
                     .first = ~0u, .last = ~0u, .dbm = -200, .max = -200, .mod = LN_UNKNOWN, .state = LN_LEARNING, .tune = LN_T_ZIGBEE, .conf = 100, .flags = 255 };
    memset(big.name, '"', LN_NAME - 1);
    memset(big.hour, 9, 24);
    const int len = ln_format(&big, out, sizeof(out) - 1);
    CHECK(len > 0 && ln_parse(out, &again) == LN_SIG && again.row.n0 == ~0u && again.hours);
}

static ln_row_t *take(ln_store_t *s, uint32_t id, uint32_t seq, uint32_t n, uint32_t first, int state)
{
    const ln_msg_t q = { .row = { .id = id, .hz = 433920000, .seq = seq, .n = n, .first = first, .last = 1798685999, .state = (uint8_t)state } };
    return ln_put(s, &q);
}
static void new_table(void)
{
    static ln_store_t s;
    take(&s, 1, 10, 40, 1798000000, LN_KNOWN);
    take(&s, 2, 20, 7, 1798000000, LN_KNOWN)->state = LN_IGNORED;
    s.seq = 20; s.tab = 0xaa;
    CHECK(!ln_other_table(&s, 0xaa, 20, 20) && !ln_other_table(&s, 0, 25, 20) && ln_other_table(&s, 0xbb, 25, 20) && ln_other_table(&s, 0, 3, 20) && ln_other_table(&s, 0xaa, 3, 20));
    ln_new_table(&s, 0xbb);
    CHECK(s.tab == 0xbb && !s.seq && s.n == 2 && ln_was_told(&s, 1) && ln_was_told(&s, 2));
    ln_row_t *r = take(&s, 1, 1, 2, 1798600000, LN_NEW);
    CHECK(r->n == 42 && r->first == 1798000000 && r->seq == 1);
    r = take(&s, 1, 5, 3, 1798600000, LN_LEARNING);
    CHECK(r->n == 43 && r->flags & LN_F_TOLD);
    r = take(&s, 2, 6, 1, 1798600000, LN_NEW);
    CHECK(r->state == LN_IGNORED && r->flags & LN_F_IGNORE);     /* to be told to it */
    CHECK(take(&s, 3, 7, 4, 1798600000, LN_NEW)->n == 4 && !ln_was_told(&s, 3));
    ln_restart(&s);                                     /* the same table once more adds nothing */
    CHECK(take(&s, 1, 5, 3, 1798600000, LN_LEARNING)->n == 43);
}

static void gone(void)
{
    static ln_store_t s;
    CHECK(ln_parse("{\"v\":1,\"t\":\"gone\",\"seq\":9,\"id\":\"0000000a\",\"into\":\"0000000b\"}", &m) == LN_GONE && m.row.id == 10 && m.into == 11 && m.seq == 9);
    CHECK(ln_parse("{\"v\":1,\"t\":\"gone\",\"seq\":9}", &m) == LN_BAD);
    for (uint32_t i = 10; i < 13; i++) { ln_msg_t q = { .row = { .id = i, .hz = 902000000, .seq = i } }; ln_put(&s, &q); }
    ln_find(&s, 10)->flags |= LN_F_SAVED;
    ln_gone(&s, 10, 11);
    CHECK(s.n == 2 && !ln_find(&s, 10) && ln_find(&s, 12) && ln_find(&s, 11)->flags & LN_F_SAVED);
    ln_gone(&s, 10, 11);
    CHECK(s.n == 2);
    CHECK(ln_parse("{\"v\":1,\"t\":\"sig\",\"id\":\"00000001\",\"hz\":902300000,\"span\":25600000}", &m) == LN_SIG && m.row.span == 25600000 && !strcmp(ln_title(&m.row), "SIGNAL"));
    CHECK(ln_parse("{\"v\":1,\"t\":\"sig\",\"id\":\"00000001\",\"hz\":902300000,\"ms\":0}", &m) == LN_SIG && !strcmp(ln_title(&m.row), "CARRIER"));
}

static void bad(void)
{
    static const char *const L[] = {
        "", "{", "{}", "[]", "HI node=tbeam1w2", "{\"v\":1}", "{\"v\":1,\"t\":\"sig\"}",
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aa\"}",                                  /* no frequency */
        "{\"v\":1,\"t\":\"sig\",\"hz\":433920000}",                                      /* no id */
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0a\",\"hz\":433920000}",                   /* seven digits */
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aaa\",\"hz\":433920000}",
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0ax\",\"hz\":433920000}",
        "{\"v\":1,\"t\":\"sig\",\"id\":\"00000000\",\"hz\":433920000}",
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aa\",\"hz\":-5}",
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aa\",\"hz\":433920000",                   /* cut off */
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aa\",\"hz\":433920000,\"name\":\"PO",
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aa\",\"hz\":433920000,}",
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aa\",\"hz\":433920000}{\"v\":1}",
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aa\" \"hz\":433920000}",
        "{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aa\",\"hz\":}", "{\"v\":1,\"t\":\"finds\"}", "{v:1}",
        "{\"v\":1,\"t\":\"sig\",\"x\":[1,2", "{\"v\":1,\"t\":\"sig\",\"x\":\"\\",
    };
    for (unsigned i = 0; i < sizeof(L) / sizeof(L[0]); i++) {
        const ln_kind_t k = ln_parse(L[i], &m);
        if (k != LN_BAD) printf("  %s -> %d\n", L[i], k);
        CHECK(k == LN_BAD);
    }
    /* Every way to cut the good one short, and one wrong byte anywhere. */
    char t[sizeof(PAGER)];
    for (size_t n = 0; n + 1 < sizeof(PAGER); n++) {
        memcpy(t, PAGER, n);
        t[n] = 0;
        CHECK(ln_parse(t, &m) == LN_BAD);
    }
    srand(7);
    for (int i = 0; i < 200000; i++) {
        memcpy(t, PAGER, sizeof(t));
        for (int k = rand() % 3; k >= 0; k--) t[rand() % (int)(sizeof(t) - 1)] = (char)(1 + rand() % 255);
        ln_parse(t, &m);
        CHECK(memchr(m.row.name, 0, LN_NAME) && m.row.mod < LN_MODS && m.row.state < LN_STATES && m.row.tune < LN_TUNES && m.row.conf <= 100);
    }
    CHECK(ln_parse("{\"v\":1,\"t\":\"sig\",\"id\":\"9f31c0aa\",\"hz\":433920000,\"dbm\":-99999,\"n\":99999999999999999999,\"name\":\"A \\u00e4 \\\"B\\\" with a very long name on it\"}", &m) == LN_SIG);
    CHECK(m.row.dbm == -200 && m.row.n == UINT32_MAX && !strcmp(m.row.name, "A ? \"B\" with a very"));
}

/* The way it comes over Bluetooth: each line in pieces as big as the link
   takes, the app's own lines between. */
static int feed(const char *line, size_t step)
{
    const size_t n = strlen(line);
    int theirs = 0;
    for (size_t at = 0; at < n; at += step) {
        const size_t k = n - at < step ? n - at : step;
        theirs += (int)(k - ls_node_lines_take((const uint8_t *)line + at, k));
    }
    return theirs;
}
static void pieces(void)
{
    static char ours[sizeof(PAGER) + 1], big[720], line[LS_NODE_LINE];
    snprintf(ours, sizeof(ours), "%s\n", PAGER);
    memset(big, 'x', sizeof(big) - 2);
    big[0] = '{';
    big[sizeof(big) - 2] = '\n';
    for (size_t step = 1; step < 300; step++) {
        int got = 0, theirs = 0;
        ls_node_lines_reset();
        const uint32_t lost = ls_node_lines_lost();
        for (int i = 0; i < 40; i++) {
            theirs += feed(i % 3 ? ours : "ST up=4 {not ours}\n", step);
            if (i == 20) CHECK(feed(big, step) == 0);       /* past the limit: dropped whole */
            while (ls_node_lines_next(line, sizeof(line))) got += ln_parse(line, &m) == LN_SIG && m.row.id == 0x9f31c0aa;
        }
        CHECK(got == 26 && theirs == 14 * 19 && ls_node_lines_lost() == lost + 1);
    }
}

static ln_store_t *S;
static ln_msg_t sig(uint32_t id, uint32_t seq, uint32_t last)
{
    ln_msg_t q = { .row = { .id = id, .hz = 400000000u + id, .seq = seq, .first = 1798000000u, .last = last, .n = 1, .dbm = -90, .flags = LN_F_DBM } };
    return q;
}

static void table(void)
{
    ln_msg_t q = sig(1, 5, 1798000000u);
    S = calloc(1, sizeof(*S));
    ln_row_t *r = ln_put(S, &q);
    CHECK(r && S->n == 1 && !ln_was_told(S, 1));
    ln_tell(S, 1);
    CHECK(ln_was_told(S, 1) && r->flags & LN_F_TOLD);
    r->flags |= LN_F_SAVED;
    q.row.last += 3600;                          /* the next hour: counted, marks kept */
    q.row.seq = 9;
    r = ln_put(S, &q);
    CHECK(S->n == 1 && ln_was_told(S, 1) && r->flags & LN_F_SAVED);
    int sum = 0;
    for (int i = 0; i < 24; i++) sum += r->hour[i];
    CHECK(sum == 2);
    q.row.seq = 7;
    q.row.n = 99;
    CHECK(ln_put(S, &q)->n == 1);               /* an older change does not undo a newer one */
    r->flags |= LN_F_IGNORE;
    r->state = LN_IGNORED;
    q.row.seq = 10;
    CHECK(ln_put(S, &q)->state == LN_IGNORED);  /* the 1W has not heard of it yet */
    ln_restart(S);
    q.row.seq = 1;
    q.row.n = 3;
    CHECK(ln_put(S, &q)->n == 3);

    /* A thousand, and then more: the table keeps its size, what was saved and
       what is not understood yet; and it does not take long. */
    const clock_t t0 = clock();
    for (uint32_t i = 2; i <= 3000; i++) {
        q = sig(i, i, 1798000000u + i);
        q.row.state = i % 10 ? LN_KNOWN : LN_LEARNING;
        ln_put(S, &q);
    }
    CHECK(S->n == LN_ROWS && ln_find(S, 1) && ln_find(S, 3000) && !ln_find(S, 1001) && ln_find(S, 2990));
    int learning = 0;
    for (int i = 0; i < S->n; i++) learning += S->row[i].state == LN_LEARNING;
    CHECK(learning == 300);
    for (int i = 0; i < 200; i++) ln_tell(S, 5000u + (uint32_t)i);      /* ids without a row */
    CHECK(ln_was_told(S, 5199) && ln_was_told(S, 5199 - 60) && !ln_was_told(S, 6000));
    static uint16_t order[LN_ROWS];
    for (int by = 0; by < LN_SORTS; by++) CHECK(ln_order(S, (ln_sort_t)by, true, order, LN_ROWS) == LN_ROWS);
    CHECK(ln_order(S, LN_BY_SEEN, false, order, LN_ROWS) == LN_ROWS - 1);
    CHECK(S->row[order[0]].id == 3000 && S->row[order[1]].id == 2999);
    ln_find(S, 2500)->dbm = -20;
    ln_find(S, 2400)->state = LN_OWN;
    CHECK(ln_order(S, LN_BY_STRONG, false, order, LN_ROWS) == LN_ROWS - 2 && S->row[order[0]].id == 2500);
    ln_find(S, 2600)->n = 50000;
    ln_order(S, LN_BY_RARE, false, order, LN_ROWS);
    CHECK(S->row[order[LN_ROWS - 3]].id == 2600);
    const double ms = 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("1000 rows: %.1f ms for 3000 changes and 9 orders, table %u KB\n", ms, (unsigned)(sizeof(*S) / 1024));
    /* The whole table through the card's format and back. */
    static ln_store_t back;
    char line[LN_LINE];
    int longest = 0;
    for (int i = 0; i < S->n; i++) {
        const int n = ln_format(&S->row[i], line, sizeof(line));
        if (n > longest) longest = n;
        CHECK(n > 0 && ln_parse(line, &m) == LN_SIG);
        ln_put(&back, &m);
    }
    CHECK(back.n == LN_ROWS && ln_was_told(&back, 1) && ln_find(&back, 1)->flags & LN_F_IGNORE && longest < 480);
    ln_row_t big = { .id = UINT32_MAX, .hz = UINT32_MAX, .bw = UINT32_MAX, .bd = UINT32_MAX, .dev = UINT32_MAX, .seq = UINT32_MAX, .n = UINT32_MAX,
        .ms = UINT32_MAX, .every = UINT32_MAX, .first = UINT32_MAX, .last = UINT32_MAX, .dbm = -200, .max = -200, .mod = LN_UNKNOWN + 1,
        .state = LN_LEARNING, .tune = LN_T_ZIGBEE, .conf = 100, .flags = 63, .span = UINT32_MAX, .name = "\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"" };
    memset(big.hour, 9, sizeof(big.hour));
    CHECK(ln_format(&big, line, sizeof(line)) > 0 && strlen(line) < 480 && ln_parse(line, &m) == LN_SIG && !memcmp(&m.row, &big, sizeof(big)));
}

static void frame(void)
{
    uint8_t b[35] = { 0x4c, 0x9d, 8, 0x20, 1, 2, 3, 4, 9, 0, 0xaa, 0xc0, 0x31, 0x9f, 0x00, 0x18, 0xdd, 0x19, 140, 0, 2, 85, (uint8_t)-71, 'P', 'O', 'C', 'S', 'A', 'G' };
    ln_row_t r;
    CHECK(ln_frame(b, sizeof(b), &r) && r.id == 0x9f31c0aa && r.hz == 433920000 && r.bw == 14000 && r.mod == LN_2FSK && r.conf == 85 && r.dbm == -71 && !strcmp(r.name, "POCSAG"));
    memset(b + 23, 'Z', 12);
    CHECK(ln_frame(b, sizeof(b), &r) && strlen(r.name) == 12);
    b[20] = 11;
    CHECK(ln_frame(b, sizeof(b), &r) && r.mod == LN_UNKNOWN);
    CHECK(!ln_frame(b, 34, &r));
    b[2] = 7;
    CHECK(!ln_frame(b, sizeof(b), &r));
}

static void words(void)
{
    char t[24];
    ln_mhz(433920000, t, sizeof(t)); CHECK(!strcmp(t, "433.920"));
    ln_mhz(161975000, t, sizeof(t)); CHECK(!strcmp(t, "161.975"));
    ln_mhz(851012500, t, sizeof(t)); CHECK(!strcmp(t, "851.0125"));
    ln_mhz(2405000000u, t, sizeof(t)); CHECK(!strcmp(t, "2405.000"));
    ln_khz(12500, t, sizeof(t)); CHECK(!strcmp(t, "12.5 kHz"));
    ln_khz(500000, t, sizeof(t)); CHECK(!strcmp(t, "500 kHz"));
    ln_khz(2000000, t, sizeof(t)); CHECK(!strcmp(t, "2.0 MHz"));
    ln_span(40, t, sizeof(t)); CHECK(!strcmp(t, "40 ms"));
    ln_span(1500, t, sizeof(t)); CHECK(!strcmp(t, "1.5 s"));
    ln_span(15000, t, sizeof(t)); CHECK(!strcmp(t, "15 s"));
    ln_span(3600000, t, sizeof(t)); CHECK(!strcmp(t, "60 min"));
}

static void heard(void)
{
    ln_msg_t m;
    char line[LN_LINE];
#define SIG(rest) "{\"v\":1,\"t\":\"sig\",\"seq\":4,\"id\":\"9f31c0aa\",\"hz\":433920000," rest "}"
    CHECK(ln_parse(SIG("\"mod\":\"unknown\",\"n\":4,\"heard\":0,\"state\":\"new\""), &m) == LN_SIG && m.row.flags & LN_F_UNHEARD);
    CHECK(ln_format(&m.row, line, sizeof(line)) > 0 && strstr(line, "\"heard\":0,") && ln_parse(line, &m) == LN_SIG && m.row.flags & LN_F_UNHEARD);
    CHECK(ln_parse(SIG("\"mod\":\"ook\",\"n\":4,\"heard\":2,\"state\":\"new\""), &m) == LN_SIG && !(m.row.flags & LN_F_UNHEARD));
    /* a 1W, or a card, from before that */
    CHECK(ln_parse(SIG("\"mod\":\"unknown\",\"n\":4,\"state\":\"new\""), &m) == LN_SIG && m.row.flags & LN_F_UNHEARD);
    CHECK(ln_parse(SIG("\"mod\":\"unknown\",\"n\":4,\"ms\":40,\"state\":\"new\""), &m) == LN_SIG && !(m.row.flags & LN_F_UNHEARD));
    CHECK(ln_parse(SIG("\"mod\":\"2fsk\",\"state\":\"new\""), &m) == LN_SIG && !(m.row.flags & LN_F_UNHEARD));
    CHECK(ln_parse(SIG("\"mod\":\"unknown\",\"state\":\"learning\""), &m) == LN_SIG && !(m.row.flags & LN_F_UNHEARD) && !m.test);
    /* heard at last: the mark goes with the new line */
    static ln_store_t s;
    ln_parse(SIG("\"heard\":0,\"state\":\"new\""), &m);
    ln_put(&s, &m);
    ln_parse("{\"v\":1,\"t\":\"sig\",\"seq\":5,\"id\":\"9f31c0aa\",\"hz\":433920000,\"mod\":\"ook\",\"heard\":1,\"state\":\"learning\"}", &m);
    CHECK(ln_put(&s, &m) && !(s.row[0].flags & LN_F_UNHEARD));
    CHECK(!strcmp(ln_band_use(152600000), "pager band") && !strcmp(ln_band_use(433920000), "ISM, remotes and sensors") && !strcmp(ln_band_use(925000000), "ISM, meters and sensors"));
    CHECK(!strcmp(ln_band_use(162550000), "weather radio band") && !ln_band_use(200000000)[0] && !ln_band_use(3000000000u)[0] && !ln_band_use(0)[0]);
}

int main(void)
{
    heard(); good(); new_table(); gone(); bad(); pieces(); table(); frame(); words();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
