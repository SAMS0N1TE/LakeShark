#include "node_mesh.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int failed, checks;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define NEAR(a, b) (fabs((double)(a) - (double)(b)) < 1e-6)

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static size_t mt_frame(uint8_t *b, uint32_t from, uint8_t flags)
{
    memset(b, 0, 40);
    put32(b, 0xFFFFFFFFu);
    put32(b + 4, from);
    put32(b + 8, 0xCAFEBABEu);
    b[12] = flags;
    b[13] = 0x08;
    return 40;
}

static size_t mc_advert(uint8_t *b, uint8_t route, uint8_t path_len, int with_pos, const char *name)
{
    size_t i = 0;
    b[i++] = (uint8_t)(route | 4u << 2);
    if (route == 0 || route == 3) { memset(b + i, 0x77, 4); i += 4; }
    b[i++] = path_len;
    const size_t pb = (size_t)(path_len & 63u) * (size_t)((path_len >> 6) + 1);
    memset(b + i, 0xA5, pb); i += pb;
    for (int k = 0; k < 32; k++) b[i++] = (uint8_t)(0x10 + k);
    put32(b + i, 1765400000u); i += 4;
    memset(b + i, 0x5A, 64); i += 64;
    b[i++] = (uint8_t)(1u | (with_pos ? 0x10u : 0u) | (name ? 0x80u : 0u));
    if (with_pos) {
        put32(b + i, (uint32_t)(int32_t)42360100); i += 4;
        put32(b + i, (uint32_t)(int32_t)-71058900); i += 4;
    }
    if (name) { memcpy(b + i, name, strlen(name)); i += strlen(name); }
    return i;
}

static void test_meshtastic(void)
{
    uint8_t b[64];
    nm_frame_t f;
    size_t n = mt_frame(b, 0x12345678u, (uint8_t)(3u << 5 | 1u << 3 | 2u));
    CHECK(nm_decode(NM_NET_MESHTASTIC, b, n, &f));
    CHECK(f.net == NM_NET_MESHTASTIC && f.to == 0xFFFFFFFFu && f.from == 0x12345678u && f.id == 0xCAFEBABEu);
    CHECK(f.hop_limit == 2 && f.hop_start == 3 && f.want_ack == 1 && f.chan_hash == 0x08 && f.hops == 1);
    CHECK(nm_node_id(&f) == 0x12345678u);
    n = mt_frame(b, 0x12345678u, 3u);
    CHECK(nm_decode(NM_NET_MESHTASTIC, b, n, &f) && f.hops == NM_HOPS_UNKNOWN);
    CHECK(!nm_decode(NM_NET_MESHTASTIC, b, 15, &f));
    n = mt_frame(b, 0, 3u);
    CHECK(!nm_decode(NM_NET_MESHTASTIC, b, n, &f));
    CHECK(!nm_decode(7, b, n, &f) && f.net == NM_NET_NONE);
    CHECK(!nm_decode(NM_NET_MESHTASTIC, NULL, 16, &f));
}

static void test_meshcore_advert(void)
{
    uint8_t b[256];
    nm_frame_t f;
    size_t n = mc_advert(b, 1, 2, 1, "Shark");
    CHECK(nm_decode(NM_NET_MESHCORE, b, n, &f));
    CHECK(f.route == 1 && f.ptype == 4 && f.path_count == 2 && f.path_size == 1 && f.hops == 2);
    CHECK(f.advert && f.adv_type == 1 && f.adv_ts == 1765400000u && !strcmp(f.name, "Shark"));
    CHECK(f.has_pos && NEAR(f.lat, 42.3601) && NEAR(f.lon, -71.0589));
    CHECK(nm_node_id(&f) == 0x1011121314151617ull);
    n = mc_advert(b, 0, (uint8_t)(1u << 6 | 3u), 0, "Relay");
    CHECK(nm_decode(NM_NET_MESHCORE, b, n, &f) && f.path_size == 2 && f.path_count == 3 && f.hops == 3);
    CHECK(f.advert && !f.has_pos && !strcmp(f.name, "Relay"));
    n = mc_advert(b, 2, 1, 0, NULL);
    CHECK(nm_decode(NM_NET_MESHCORE, b, n, &f) && f.hops == NM_HOPS_UNKNOWN && f.advert && !f.name[0]);
}

static void test_meshcore_bad(void)
{
    uint8_t b[256];
    nm_frame_t f;
    size_t n = mc_advert(b, 1, (uint8_t)(3u << 6 | 1u), 0, "X");
    CHECK(!nm_decode(NM_NET_MESHCORE, b, n, &f));
    b[0] = 1u | 2u << 2;
    b[1] = 40;
    CHECK(!nm_decode(NM_NET_MESHCORE, b, 30, &f));
    b[1] = 0;
    b[2] = 0xEE;
    CHECK(nm_decode(NM_NET_MESHCORE, b, 3, &f) && f.ptype == 2 && !f.advert && nm_node_id(&f) == 0);
    CHECK(!nm_decode(NM_NET_MESHCORE, b, 2, &f));
    n = mc_advert(b, 1, 0, 1, NULL);
    CHECK(nm_decode(NM_NET_MESHCORE, b, n - 5, &f) && !f.advert && !f.has_pos);
    b[0] = 0u | 4u << 2;
    CHECK(!nm_decode(NM_NET_MESHCORE, b, 5, &f));
}

static void test_names(void)
{
    uint8_t b[256];
    nm_frame_t f;
    size_t n = mc_advert(b, 1, 0, 0, "ab\x01" "c\x7f");
    CHECK(nm_decode(NM_NET_MESHCORE, b, n, &f) && !strcmp(f.name, "ab?c?"));
    n = mc_advert(b, 1, 0, 0, "0123456789abcdefghijkl\xe2\x82\xac");
    CHECK(nm_decode(NM_NET_MESHCORE, b, n, &f) && !strcmp(f.name, "0123456789abcdefghijkl"));
    n = mc_advert(b, 1, 0, 0, "0123456789abcdefghij\xe2\x82\xac" "z");
    CHECK(nm_decode(NM_NET_MESHCORE, b, n, &f) && !strcmp(f.name, "0123456789abcdefghij\xe2\x82\xac"));
    n = mc_advert(b, 1, 0, 0, "Cats\xf0\x9f\x90\x88");
    CHECK(nm_decode(NM_NET_MESHCORE, b, n, &f) && !strcmp(f.name, "Cats\xf0\x9f\x90\x88"));
}


static nm_t M;

static void mk_rx(char lines[4][256], int *n, unsigned seq, const char *tag, const uint8_t *b, unsigned len, uint16_t crc)
{
    *n = 0;
    snprintf(lines[(*n)++], 256, "MR %u %s %lu %.1f %.1f %u %04x %lu", seq, tag, 913125000ul, -87.5, 6.5, len, crc, 123456ul);
    for (unsigned k = 1; (k - 1) * 96 < len; k++) {
        int w = snprintf(lines[*n], 256, "MD %u %u ", seq, k);
        for (unsigned i = (k - 1) * 96; i < len && i < k * 96; i++) w += snprintf(lines[*n] + w, (size_t)(256 - w), "%02x", b[i]);
        (*n)++;
    }
}

static void test_crc_tags(void)
{
    CHECK(nm_crc16((const uint8_t *)"123456789", 9) == 0x29B1);
    CHECK(nm_net_of_tag("MC") == NM_NET_MESHCORE && nm_net_of_tag("MF") == NM_NET_MESHTASTIC);
    CHECK(nm_net_of_tag("LM") == NM_NET_MESHTASTIC && nm_net_of_tag("ZW") == NM_NET_NONE && nm_net_of_tag(NULL) == NM_NET_NONE);
}

static void test_rx(void)
{
    nm_init(&M);
    uint8_t b[255];
    size_t n = mt_frame(b, 0x12345678u, (uint8_t)(3u << 5 | 2u));
    for (size_t i = n; i < 200; i++) b[i] = (uint8_t)(i * 7);
    char L[4][256];
    int nl;
    nm_rx_t out;
    mk_rx(L, &nl, 41, "MF", b, 200, nm_crc16(b, 200));
    CHECK(nl == 4);
    CHECK(nm_line(&M, L[0], &out) == NM_L_TAKEN);
    CHECK(nm_line(&M, L[1], &out) == NM_L_TAKEN);
    CHECK(nm_line(&M, L[2], &out) == NM_L_TAKEN);
    memset(&out, 0, sizeof(out));
    CHECK(nm_line(&M, L[3], &out) == NM_L_FRAME);
    CHECK(out.len == 200 && !memcmp(out.b, b, 200) && out.seq == 41 && out.net == NM_NET_MESHTASTIC && !strcmp(out.tag, "MF"));
    CHECK(out.hz == 913125000u && out.rssi_t == -875 && out.snr_t == 65 && out.node_ms == 123456u);
    CHECK(M.frames == 1 && M.mt == 1 && M.mc == 0 && M.dropped == 0);

    mk_rx(L, &nl, 42, "MF", b, 200, (uint16_t)(nm_crc16(b, 200) ^ 1u));
    for (int i = 0; i < 3; i++) nm_line(&M, L[i], &out);
    CHECK(nm_line(&M, L[3], &out) == NM_L_DROP && M.dropped == 1 && M.frames == 1);

    mk_rx(L, &nl, 43, "MF", b, 200, nm_crc16(b, 200));
    nm_line(&M, L[0], &out);
    nm_line(&M, L[1], &out);
    CHECK(nm_line(&M, L[3], &out) == NM_L_DROP && M.dropped == 2);
    CHECK(nm_line(&M, L[2], &out) == NM_L_DROP && M.dropped == 2);

    mk_rx(L, &nl, 44, "MF", b, 200, nm_crc16(b, 200));
    nm_line(&M, L[0], &out);
    nm_line(&M, L[1], &out);
    mk_rx(L, &nl, 45, "MF", b, 50, nm_crc16(b, 50));
    CHECK(nm_line(&M, L[0], &out) == NM_L_TAKEN && M.dropped == 3);
    CHECK(nm_line(&M, L[1], &out) == NM_L_FRAME && out.len == 50 && M.frames == 2);

    CHECK(nm_line(&M, "MD 46 1 00ff", &out) == NM_L_DROP && M.dropped == 4);
    CHECK(nm_line(&M, "MD 46 2 00ff", &out) == NM_L_DROP && M.dropped == 4);

    CHECK(nm_line(&M, "MR 47 MF 913125000 -80.0 5.0 4 1234 9", &out) == NM_L_TAKEN);
    CHECK(nm_line(&M, "MD 47 1 00ff00", &out) == NM_L_DROP && M.dropped == 5);
    CHECK(nm_line(&M, "MR 48 MF 913125000 -80.0 5.0 0 1234 9", &out) == NM_L_DROP && M.dropped == 6);
    CHECK(nm_line(&M, "MR 48 MF 913125000 -80.0 5.0 256 1234 9", &out) == NM_L_DROP);
    CHECK(nm_line(&M, "MR 48 MF 913125000 -80.0 5.0 4 123 9", &out) == NM_L_DROP);
    CHECK(nm_line(&M, "MR 65536 MF 913125000 -80.0 5.0 4 1234 9", &out) == NM_L_DROP);
    CHECK(nm_line(&M, "MR 48 MF 913125000 -80.0", &out) == NM_L_DROP);

    uint8_t c[120];
    n = mc_advert(c, 1, 1, 1, "Shark");
    mk_rx(L, &nl, 65535, "MC", c, (unsigned)n, nm_crc16(c, n));
    nm_line(&M, L[0], &out);
    int r = 0;
    for (int i = 1; i < nl; i++) r = nm_line(&M, L[i], &out);
    CHECK(r == NM_L_FRAME && out.seq == 65535 && out.net == NM_NET_MESHCORE && M.mc == 1);
    nm_frame_t f;
    CHECK(nm_decode(out.net, out.b, out.len, &f) && f.advert && !strcmp(f.name, "Shark"));

    CHECK(nm_line(&M, "ST up=1 job=mesh", &out) == NM_L_NONE);
    CHECK(nm_line(&M, "OK stop", &out) == NM_L_NONE);
    CHECK(nm_line(&M, "ER census busy", &out) == NM_L_NONE);
    CHECK(nm_line(&M, "", &out) == NM_L_NONE);
}

static void test_job_gate(void)
{
    nm_init(&M);
    CHECK(nm_line(&M, "OK mesh MediumFast 913.1250 sf9 bw250 cr5 sync=2B pre=16", NULL) == NM_L_JOB);
    CHECK(M.net == NM_NET_MESHTASTIC && M.hz == 913125000u && M.sf == 9 && M.bw_khz == 250 && M.cr == 5);
    CHECK(M.sync == 0x2B && M.pre == 16 && !strcmp(M.preset, "MediumFast"));
    CHECK(nm_line(&M, "OK mesh MeshCore 910.5250 sf7 bw62 cr5 sync=12 pre=32", NULL) == NM_L_JOB);
    CHECK(M.net == NM_NET_MESHCORE && M.hz == 910525000u && M.pre == 32 && M.sync == 0x12);
    CHECK(nm_line(&M, "OK mesh BLE ch37 2402.0000", NULL) == NM_L_JOB && M.net == NM_NET_NONE);
    CHECK(!M.have_gate && !M.armed && M.pa_dc == NM_SIG_UNKNOWN);
    CHECK(nm_line(&M, "OK mesh arm -9 pa=41.5 by=link", NULL) == NM_L_GATE);
    CHECK(M.armed && M.have_gate && M.dbm == -9 && M.pa_dc == 415 && !strcmp(M.by, "link"));
    CHECK(nm_line(&M, "MX disarm link", NULL) == NM_L_GATE && !M.armed && !strcmp(M.why, "link"));
    CHECK(nm_line(&M, "OK mesh arm 22 pa=40.0 by=usb", NULL) == NM_L_GATE && M.armed && M.dbm == 22);
    CHECK(nm_line(&M, "MX latch 70.4", NULL) == NM_L_GATE && !M.armed && M.latched && M.pa_dc == 704);
    CHECK(nm_line(&M, "ER mesh arm hot 66.0", NULL) == NM_L_ER && M.latched && !M.armed && !strcmp(M.why, "arm hot 66.0"));
    CHECK(nm_line(&M, "MX armed=1 dbm=5 sent=3 fail=1 queued=0 latch=0 pa=44.0 trip=70 clear=55 by=usb job=mesh", NULL) == NM_L_GATE);
    CHECK(M.armed && M.dbm == 5 && !M.latched && M.pa_dc == 440 && !strcmp(M.by, "usb"));
    CHECK(nm_line(&M, "OK mesh disarm", NULL) == NM_L_GATE && !M.armed);
    CHECK(nm_line(&M, "ER mesh radio 5", NULL) == NM_L_ER && !strcmp(M.why, "radio 5"));
    nm_init(&M);
    CHECK(nm_line(&M, "MX stat job=mesh frames=3 bad=0 irq=0004 preambles=5 polls=900 rssi_pre=-98 floor=-112", NULL) == NM_L_STAT);
    CHECK(!M.have_gate && !M.armed && M.pa_dc == NM_SIG_UNKNOWN);
    CHECK(nm_line(&M, "MX armed=1 dbm=0 sent=2 fail=0 queued=0 latch=0 pa=40.0 trip=70 clear=55 by=link job=mesh", NULL) == NM_L_GATE && M.armed && M.have_gate);
    CHECK(nm_line(&M, "MX stat job=mesh frames=3 bad=0 irq=0004 preambles=5 polls=900 rssi_pre=-98 floor=-112", NULL) == NM_L_STAT && M.armed);
    CHECK(nm_line(&M, "OK mesh LongFast 906.875 sf11 bw250 cr5 sync=2B pre=16", NULL) == NM_L_JOB && M.hz == 906875000u && M.sf == 11);
    CHECK(nm_line(&M, "OK mesh LongFast 906.8750123 sf11", NULL) == NM_L_JOB && M.hz == 906875012u);
    CHECK(nm_line(&M, "OK mesh LongFast x906 sf11", NULL) == NM_L_JOB && M.hz == 0);
    CHECK(nm_line(&M, "OK mesh LongFast 5000.0 sf11", NULL) == NM_L_JOB && M.hz == 0);
    nm_rx_t o;
    CHECK(nm_line(&M, "MR 9 MF 913125000 -120.25 -7.5 2 0000 1", &o) == NM_L_TAKEN && M.cur.rssi_t == -1203 && M.cur.snr_t == -75);
    CHECK(nm_line(&M, "MR 9 MF 913125000 -1x0 -7.5 2 0000 1", &o) == NM_L_DROP);
    CHECK(nm_line(&M, "MR 9 MF 913125000 - -7.5 2 0000 1", &o) == NM_L_DROP);
}

static void test_sends(void)
{
    nm_init(&M);
    nm_send_t *a = nm_send_begin(&M, 52, 900, 10);
    nm_send_t *b = nm_send_begin(&M, 30, 901, 11);
    CHECK(a->seq == 0 && b->seq == 1 && a->state == NM_TX_WAIT && a->ref == 900);
    CHECK(nm_line(&M, "OK mtx 0 52", NULL) == NM_L_SEND && a->state == NM_TX_QUEUED);
    CHECK(nm_line(&M, "MT 0 sent 52 120 -9", NULL) == NM_L_SEND && a->state == NM_TX_SENT && a->ms == 120 && a->dbm == -9);
    CHECK(M.sent == 1);
    CHECK(nm_line(&M, "ER mtx 1 host only", NULL) == NM_L_SEND && b->state == NM_TX_FAIL && !strcmp(b->why, "host only"));
    CHECK(M.failed == 0 && M.refused == 1);
    CHECK(nm_line(&M, "MT 7 fail nojob", NULL) == NM_L_SEND && M.failed == 1 && M.refused == 1);
    CHECK(nm_line(&M, "MT 1 fail radio 5", NULL) == NM_L_SEND && !strcmp(b->why, "radio 5"));
    nm_send_t *c = nm_send_begin(&M, 40, 902, 12);
    nm_send_t *d = nm_send_begin(&M, 40, 903, 13);
    nm_send_t *e = nm_send_begin(&M, 40, 904, 14);
    CHECK(nm_line(&M, "ER mtx 2 band", NULL) == NM_L_SEND && c->state == NM_TX_FAIL && !strcmp(c->why, "band") && M.refused == 2 && M.failed == 2);
    CHECK(nm_line(&M, "OK mtx 3 40", NULL) == NM_L_SEND && d->state == NM_TX_QUEUED);
    CHECK(nm_line(&M, "OK mtx 4 40", NULL) == NM_L_SEND && e->state == NM_TX_QUEUED);
    M.armed = true;
    CHECK(nm_line(&M, "ER mesh arm hot 71.0", NULL) == NM_L_ER && !M.armed && M.latched);
    CHECK(nm_line(&M, "MT 3 fail hot", NULL) == NM_L_SEND && d->state == NM_TX_FAIL && !strcmp(d->why, "hot"));
    CHECK(nm_line(&M, "MT 4 fail band", NULL) == NM_L_SEND && e->state == NM_TX_FAIL && !strcmp(e->why, "band") && M.failed == 4 && M.refused == 2);
    CHECK(nm_send_find(&M, 0) == a);
    for (int i = 0; i < NM_SENDS; i++) nm_send_begin(&M, 1, 0, 0);
    CHECK(nm_send_find(&M, 0) == NULL && nm_send_find(&M, 7) != NULL);
    M.tx_seq = 65535;
    CHECK(nm_send_begin(&M, 1, 0, 0)->seq == 65535 && nm_send_begin(&M, 1, 0, 0)->seq == 0);
}

static int node_parse(const char *line, uint8_t *buf, size_t *have, unsigned *next, unsigned *parts)
{
    unsigned seq, k, n;
    char hex[512];
    if (sscanf(line, "mtx %u %u/%u %511s", &seq, &k, &n, hex) != 4 || k != *next || (k > 1 && n != *parts)) return -1;
    *parts = n;
    const size_t hl = strlen(hex);
    if (hl & 1 || *have + hl / 2 > 255) return -1;
    for (size_t i = 0; i < hl / 2; i++) {
        unsigned v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1) return -1;
        buf[(*have)++] = (uint8_t)v;
    }
    (*next)++;
    return k == n ? 1 : 0;
}

static void test_tx_lines(void)
{
    uint8_t f[255], got[255];
    for (int i = 0; i < 255; i++) f[i] = (uint8_t)(i * 31 + 3);
    static char L[300][256];
    int n = nm_tx_lines(77, f, 255, 239, L[0], sizeof(L[0]), 8);
    CHECK(n == 3);
    size_t have = 0;
    unsigned next = 1, parts = 0;
    int done = 0;
    for (int i = 0; i < n; i++) {
        CHECK(strlen(L[i]) <= 239);
        done = node_parse(L[i], got, &have, &next, &parts);
        CHECK(done >= 0);
    }
    CHECK(done == 1 && have == 255 && !memcmp(got, f, 255) && !strncmp(L[0], "mtx 77 1/3 ", 11));
    n = nm_tx_lines(65535, f, 255, 111, L[0], sizeof(L[0]), 8);
    CHECK(n == 6);
    have = 0; next = 1; parts = 0;
    for (int i = 0; i < n; i++) { CHECK(strlen(L[i]) <= 111); done = node_parse(L[i], got, &have, &next, &parts); }
    CHECK(done == 1 && have == 255 && !memcmp(got, f, 255));
    CHECK(nm_tx_lines(1, f, 10, 239, L[0], sizeof(L[0]), 8) == 1 && !strcmp(L[0], "mtx 1 1/1 032241607f9ebddcfb1a"));
    CHECK(nm_tx_lines(1, f, 255, 20, L[0], sizeof(L[0]), 8) == -1);
    CHECK(nm_tx_lines(1, f, 255, 20, L[0], sizeof(L[0]), 300) == 255);
    CHECK(nm_tx_lines(1, f, 255, 19, L[0], sizeof(L[0]), 300) == -1);
    CHECK(nm_tx_lines(1, f, 0, 239, L[0], sizeof(L[0]), 8) == -1);
    CHECK(nm_tx_lines(1, f, 256, 239, L[0], sizeof(L[0]), 8) == -1);
    CHECK(nm_tx_lines(1, f, 255, 239, L[0], 112, 8) == 6);
}

static void test_heard(void)
{
    nm_init(&M);
    uint8_t b[256];
    nm_frame_t f;
    size_t n = mt_frame(b, 0x1234u, (uint8_t)(3u << 5 | 1u));
    nm_decode(NM_NET_MESHTASTIC, b, n, &f);
    const nm_heard_t *h = nm_heard_add(&M, &f, -900, 55, 100);
    CHECK(h && M.nheard == 1 && h->count == 1 && h->hops == 2 && h->id == 0x1234u && h->rssi_t == -900);
    h = nm_heard_add(&M, &f, -800, 60, 200);
    CHECK(h && M.nheard == 1 && h->count == 2 && h->rssi_t == -800 && h->at == 200);
    n = mc_advert(b, 1, 3, 0, "Relay");
    nm_decode(NM_NET_MESHCORE, b, n, &f);
    h = nm_heard_add(&M, &f, -700, 70, 300);
    CHECK(h && M.nheard == 2 && M.heard[0].net == NM_NET_MESHCORE && !strcmp(M.heard[0].name, "Relay") && M.heard[1].id == 0x1234u);
    n = mt_frame(b, 0xFFFFFFFFu, 3u);
    nm_decode(NM_NET_MESHTASTIC, b, n, &f);
    CHECK(!nm_heard_add(&M, &f, 0, 0, 0));
    b[0] = 1u | 2u << 2; b[1] = 0; b[2] = 9;
    nm_decode(NM_NET_MESHCORE, b, 3, &f);
    CHECK(!nm_heard_add(&M, &f, 0, 0, 0) && M.nheard == 2);
    for (uint32_t i = 0; i < NM_HEARD + 3; i++) {
        n = mt_frame(b, 0x5000u + i, 3u);
        nm_decode(NM_NET_MESHTASTIC, b, n, &f);
        nm_heard_add(&M, &f, 0, 0, 400 + i);
    }
    CHECK(M.nheard == NM_HEARD && M.heard[0].id == 0x5000u + NM_HEARD + 2 && M.heard[NM_HEARD - 1].id == 0x5003u);
    nm_clear(&M);
    CHECK(M.nheard == 0 && M.frames == 0);
}

static void test_ipc(void)
{
    uint8_t f[255], m1[NM_IPC_DATA], m2[NM_IPC_DATA];
    for (int i = 0; i < 255; i++) f[i] = (uint8_t)(255 - i);
    nm_ipc_head_t h = { NM_NET_MESHCORE, 1, 0, 300, 255, 910525000u, -905, 72 };
    const int a = nm_ipc_pack(&h, f, m1);
    h.part = 2;
    const int b = nm_ipc_pack(&h, f, m2);
    CHECK(a == NM_IPC_DATA && b == NM_IPC_HEAD + 255 - NM_IPC_CHUNK);
    h.part = 3;
    CHECK(nm_ipc_pack(&h, f, m2) == -1);
    nm_ipc_head_t g;
    const uint8_t *chunk;
    size_t cl;
    nm_join_t j;
    memset(&j, 0, sizeof(j));
    CHECK(nm_ipc_unpack(m1, (size_t)a, &g, &chunk, &cl) && g.part == 1 && g.parts == 2 && g.seq == 300 && g.len == 255);
    CHECK(g.hz == 910525000u && g.rssi_t == -905 && g.snr_t == 72 && g.net == NM_NET_MESHCORE && cl == NM_IPC_CHUNK);
    CHECK(nm_join(&j, &g, chunk, cl) == NM_J_MORE);
    CHECK(nm_ipc_unpack(m2, (size_t)b, &g, &chunk, &cl) && g.part == 2);
    CHECK(nm_join(&j, &g, chunk, cl) == NM_J_DONE && j.len == 255 && !memcmp(j.b, f, 255) && j.net == NM_NET_MESHCORE);
    CHECK(nm_join(&j, &g, chunk, cl) == NM_J_BAD);
    CHECK(!nm_ipc_unpack(m1, (size_t)a - 1, &g, &chunk, &cl));
    m1[0] = 2;
    CHECK(!nm_ipc_unpack(m1, (size_t)a, &g, &chunk, &cl));
    m1[0] = 1;
    nm_ipc_unpack(m1, (size_t)a, &g, &chunk, &cl);
    nm_join(&j, &g, chunk, cl);
    nm_ipc_unpack(m2, (size_t)b, &g, &chunk, &cl);
    g.seq = 301;
    CHECK(nm_join(&j, &g, chunk, cl) == NM_J_BAD);
    nm_ipc_head_t s = { NM_NET_MESHTASTIC, 1, 0, 9, 40, 0, 0, 0 };
    const int c = nm_ipc_pack(&s, f, m1);
    CHECK(c == NM_IPC_HEAD + 40 && nm_ipc_unpack(m1, (size_t)c, &g, &chunk, &cl) && nm_join(&j, &g, chunk, cl) == NM_J_DONE);
    nm_txr_t r = { NM_TX_SENT, 900, 12, -9, 120, "sent" }, q;
    uint8_t t[32];
    CHECK(nm_txr_pack(&r, t) == 28 && nm_txr_unpack(t, 28, &q));
    CHECK(q.state == NM_TX_SENT && q.ref == 900 && q.seq == 12 && q.dbm == -9 && q.ms == 120 && !strcmp(q.why, "sent"));
    CHECK(!nm_txr_unpack(t, 27, &q));
}

int main(void)
{
    test_meshtastic();
    test_meshcore_advert();
    test_meshcore_bad();
    test_names();
    test_crc_tags();
    test_rx();
    test_job_gate();
    test_sends();
    test_tx_lines();
    test_heard();
    test_ipc();
    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
