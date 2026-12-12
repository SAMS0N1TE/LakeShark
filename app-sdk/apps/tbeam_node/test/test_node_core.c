/* Host test for the NODE core (../node_core.c): line joining across
 * notifications, every event line in PROTOCOL.md, and advert matching.
 * Build and run with test/run_tests.py (gcc -Wall -Wextra -Werror). */
#include "node.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed, checks;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define NEAR(a, b) (fabs((double)(a) - (double)(b)) < 1e-3)

static node_t N;
static char got[8][NODE_LINE_MAX];
static int ngot;
static void take(const char *line, void *ctx)
{
    (void)ctx;
    if (ngot < 8) snprintf(got[ngot], sizeof(got[0]), "%s", line);
    ngot++;
}
static void feed(node_rx_t *rx, const char *s) { node_rx_feed(rx, (const uint8_t *)s, strlen(s), take, NULL); }
static int line(const char *s, node_ev_t *ev) { return node_line(&N, s, 1000, NULL, ev); }

static void test_join(void)
{
    node_rx_t rx;
    memset(&rx, 0, sizeof(rx));
    ngot = 0;
    feed(&rx, "HI node=tbeam1w2 na");          /* one line in three notifications */
    feed(&rx, "me=LS-NODE-1A2B fw=0.3");
    CHECK(ngot == 0);
    feed(&rx, " radio=ok\nPONG 12");           /* the end of one, the start of the next */
    CHECK(ngot == 1 && !strcmp(got[0], "HI node=tbeam1w2 name=LS-NODE-1A2B fw=0.3 radio=ok"));
    feed(&rx, "34\r\nST up=5\n\n");            /* CRLF, an empty line */
    CHECK(ngot == 3 && !strcmp(got[1], "PONG 1234") && !strcmp(got[2], "ST up=5"));
    char big[400];
    memset(big, 'x', sizeof(big) - 2);
    big[sizeof(big) - 2] = '\n';
    big[sizeof(big) - 1] = 0;
    feed(&rx, big);                             /* too long: dropped whole */
    CHECK(ngot == 3 && rx.overflows == 1);
    feed(&rx, "OK stop\n");
    CHECK(ngot == 4 && !strcmp(got[3], "OK stop"));
    /* a 240-byte line in mtu-3 pieces of 20 */
    char l240[242];
    memset(l240, 'a', 240);
    memcpy(l240, "WF ", 3);
    l240[240] = '\n';
    l240[241] = 0;
    for (int i = 0; i < 241; i += 20) node_rx_feed(&rx, (const uint8_t *)l240 + i, i + 20 <= 241 ? 20 : 241 - i, take, NULL);
    CHECK(ngot == 5 && strlen(got[4]) == 240);
}

static void test_hi_st(void)
{
    node_ev_t ev;
    CHECK(line("HI node=tbeam1w2 name=LS-NODE-1A2B fw=0.3.1 mac=aa:bb:cc:dd:1a:2b radio=ok lr=1.24 spi_khz=16000 session_khz=26666 caps=watch,survey,census,wd", &ev) == NL_HI);
    CHECK(N.have_hi && !strcmp(N.name, "LS-NODE-1A2B") && !strcmp(N.fw, "0.3.1") && !strcmp(N.lr, "1.24"));
    CHECK(!strcmp(N.caps, "watch,survey,census,wd") && !strcmp(N.session_khz, "26666"));
    CHECK(line("ST up=1234 job=watch wd=1 bat=4.05 pa=41.5 heap=123456 psram=7000000 gps=1,7 ev=42", &ev) == NL_ST);
    CHECK(N.job_id == NODE_JOB_WATCH && N.wd_on && NEAR(N.bat_v, 4.05) && NEAR(N.pa_c, 41.5) && !strcmp(N.gps, "1,7"));
    CHECK(line("ST up=1 job=idle wd=0 bat=3980 pa=- heap=1 psram=1 gps=0,0 ev=0", &ev) == NL_ST);
    CHECK(N.job_id == NODE_JOB_IDLE && !N.wd_on && NEAR(N.bat_v, 3.98) && N.pa_c < -999);
    CHECK(line("PONG 98765", &ev) == NL_PONG && N.pong_ms == 98765);
    CHECK(line("OK survey 450 470", &ev) == NL_OK && N.job_id == NODE_JOB_SURVEY);
    CHECK(line("JOB survey done", &ev) == NL_JOB && N.job_id == NODE_JOB_IDLE);
    CHECK(line("OK mesh MediumFast 913.1250 sf9 bw250 cr5 sync=2B pre=16", &ev) == NL_OK && N.job_id == NODE_JOB_MESH);
    CHECK(!strcmp(node_job_name(N.job_id), "mesh"));
    CHECK(line("OK stop", &ev) == NL_OK && N.job_id == NODE_JOB_IDLE);
    CHECK(line("OK mesh arm -9 pa=40.0 by=link", &ev) == NL_OK && N.job_id == NODE_JOB_IDLE);
    CHECK(line("OK mesh disarm", &ev) == NL_OK && N.job_id == NODE_JOB_IDLE);
    CHECK(line("ST up=5 job=mesh wd=0 bat=4.00 pa=40.0 heap=1 psram=1 gps=0,0 ev=1", &ev) == NL_ST && N.job_id == NODE_JOB_MESH);
    CHECK(line("OK mesh arm 5 pa=40.0 by=link", &ev) == NL_OK && N.job_id == NODE_JOB_MESH);
    CHECK(line("OK mtx 3 40", &ev) == NL_OK && N.job_id == NODE_JOB_MESH);
    CHECK(line("JOB mesh done", &ev) == NL_JOB && N.job_id == NODE_JOB_IDLE);
    CHECK(line("OK wd on", &ev) == NL_OK && N.wd_on);
    CHECK(line("ER survey span crosses the LF/HF split", &ev) == NL_ER && !strcmp(N.last_er, "survey span crosses the LF/HF split"));
    CHECK(line("XX something new", &ev) == NL_OTHER);
}

static void test_watch(void)
{
    node_ev_t ev;
    const uint32_t hz[2] = { 851012500u, 852500000u };
    node_watch_set(&N, hz, 2);
    CHECK(line("CA 851012500 on 23.5 -87.0", &ev) == NL_CA_ON && ev.index == 0);
    CHECK(N.chan[0].on && N.chan[0].keyups == 1 && NEAR(N.chan[0].db, 23.5) && NEAR(N.chan[0].dbfs, -87.0));
    CHECK(N.chan[0].hist[NODE_HIST - 1] == 1);
    CHECK(line("WS 120 85/pass 14/dwell 851012500:22.0:-110 852500000:1.5:-111.5", &ev) == NL_WS);
    CHECK(N.ws_passes == 120 && NEAR(N.ws_ms_pass, 85) && NEAR(N.ws_ms_dwell, 14));
    CHECK(NEAR(N.chan[0].db, 22.0) && NEAR(N.chan[1].floor_dbfs, -111.5) && NEAR(N.chan[1].db, 1.5));
    CHECK(N.chan[0].hist[NODE_HIST - 2] == 1 && N.chan[0].hist[NODE_HIST - 1] == 1);   /* still keyed */
    CHECK(line("CA 851012500 off 2300 25.0", &ev) == NL_CA_OFF && ev.index == 0);
    CHECK(!N.chan[0].on && N.chan[0].last_ms == 2300 && NEAR(N.chan[0].peak_db, 25.0));
    CHECK(N.ca_n == 2 && !N.ca_log[N.ca_head].on && N.ca_log[N.ca_head].ms == 2300 && NEAR(N.ca_log[N.ca_head].db, 25.0));
    CHECK(N.ca_log[(N.ca_head + NODE_CA_LOG - 1) % NODE_CA_LOG].on && NEAR(N.ca_log[(N.ca_head + NODE_CA_LOG - 1) % NODE_CA_LOG].dbfs, -87.0));
    CHECK(line("WS 240 85/pass 14/dwell 851012500:0.5:-110", &ev) == NL_WS);
    CHECK(N.chan[0].hist[NODE_HIST - 1] == 0 && N.chan[1].hist[NODE_HIST - 1] == 0);
    CHECK(line("CA 853000000 on 12 -95", &ev) == NL_CA_ON && ev.index == 2 && N.nchan == 3);   /* started elsewhere */
    CHECK(N.ca_log[N.ca_head].node_ms == 0);                                               /* older firmware */
    CHECK(line("CA 154785000 on 18.2 -71.0 123456", &ev) == NL_CA_ON && N.ca_log[N.ca_head].node_ms == 123456u);
    CHECK(NEAR(N.ca_log[N.ca_head].dbfs, -71.0));
    CHECK(line("CA 154785000 off 900 19.0 4000000000", &ev) == NL_CA_OFF && N.ca_log[N.ca_head].node_ms == 4000000000u && N.ca_log[N.ca_head].ms == 900);
    CHECK(line("CA x on", &ev) == NL_BAD);
}

static void test_survey(void)
{
    node_ev_t ev;
    char l[200];
    char hex[129];
    for (int i = 0; i < 64; i++) snprintf(hex + i * 2, 3, "%02x", 40 + i);
    snprintf(l, sizeof(l), "SV 450000000 470000000 0 %s", hex);
    CHECK(line(l, &ev) == NL_SV && N.sv_lo == 450000000u && N.sv_hi == 470000000u);
    CHECK(N.sv_cur[0] == 40 && N.sv_cur[63] == 103 && N.sv_passes == 0);
    snprintf(l, sizeof(l), "SV 450000000 470000000 64 %s", hex);
    CHECK(line(l, &ev) == NL_SV && N.sv_cur[64] == 40 && N.sv_passes == 1);
    for (int i = 0; i < 64; i++) snprintf(hex + i * 2, 3, "%02x", 30);
    snprintf(l, sizeof(l), "SV 450000000 470000000 0 %s", hex);
    line(l, &ev);
    CHECK(N.sv_cur[10] == 30 && N.sv_peak[10] == 50);               /* peak held */
    snprintf(l, sizeof(l), "SV 460000000 470000000 0 %s", hex);
    line(l, &ev);
    CHECK(N.sv_peak[10] == 30 && N.sv_peak[100] == 0);              /* a new span clears */
    CHECK(line("SP 462125000 -61.5 1000 400", &ev) == NL_SP && N.sp_hz == 462125000u && NEAR(N.sp_dbfs, -61.5) && N.sp_steps == 400);
}

static void test_wardrive(void)
{
    node_ev_t ev;
    node_wardrive_clear(&N);
    node_pos_t pos = { true, 26.5, -81.9 };
    CHECK(node_line(&N, "WF aa:bb:cc:00:00:01 -61 6 WPA2 Home Net 5G", 10, &pos, &ev) == NL_WF && ev.fresh);
    const node_wf_t *w = &N.wf[ev.index];
    CHECK(w->rssi == -61 && w->ch == 6 && !strcmp(w->auth, "WPA2") && !strcmp(w->ssid, "Home Net 5G") && w->has_pos && NEAR(w->lat, 26.5));
    CHECK(node_line(&N, "WF aa:bb:cc:00:00:01 -70 6 WPA2 Home Net 5G", 20, NULL, &ev) == NL_WF && !ev.fresh);
    CHECK(node_line(&N, "WF aa:bb:cc:00:00:02 -80 11 OPEN ", 20, NULL, &ev) == NL_WF && ev.fresh);
    CHECK(N.wf_unique == 2 && N.wf_lines == 3 && N.wf_per_ch[6] == 1 && N.wf_per_ch[11] == 1);
    CHECK(node_line(&N, "BL 11:22:33:44:55:66 1 -55 findmy -", 30, NULL, &ev) == NL_BL && ev.fresh);
    CHECK(N.bl[ev.index].rssi == -55 && !strcmp(N.bl[ev.index].kind, "findmy") && N.bl_unique == 1);
    CHECK(node_line(&N, "BL 11:22:33:44:55:77 0 -70 audio Pixel Buds Pro", 30, NULL, &ev) == NL_BL);
    CHECK(!strcmp(N.bl[ev.index].name, "Pixel Buds Pro"));
    CHECK(node_line(&N, "DT tracker 11:22:33:44:55:66 findmy seen=12m n=40 rssi=-58", 40, &pos, &ev) == NL_DT && ev.fresh);
    CHECK(N.ntrk == 1 && N.trk[0].seen_min == 12 && N.trk[0].count == 40 && N.trk[0].rssi == -58 && N.trk[0].moved == -1 && N.trk[0].has_pos);
    CHECK(node_line(&N, "DT tracker 11:22:33:44:55:66 findmy seen=17m n=55 rssi=-60 moved=850", 50, NULL, &ev) == NL_DT && !ev.fresh);
    CHECK(N.ntrk == 1 && N.trk[0].seen_min == 17 && N.trk[0].moved == 850 && N.trk[0].reports == 2);
    CHECK(node_line(&N, "WF zz 1 2 3", 50, NULL, &ev) == NL_BAD);
    CHECK(line("GP 26.6411230 -81.8723450 3.2 9 0.9 120501", &ev) == NL_GP);
    CHECK(N.gp_fix && fabs(N.gp_lat - 26.641123) < 1e-7 && fabs(N.gp_lon + 81.872345) < 1e-7 && N.gp_sats == 9 && !strcmp(N.gp_utc, "120501"));
    CHECK(line("GP nofix sats=3 utc=120510", &ev) == NL_GP && !N.gp_fix && N.gp_sats == 3);
}

static void test_census_fb(void)
{
    node_ev_t ev;
    node_census_clear(&N, 433920000u);
    CHECK(line("XT 12.5 433921500 1500 -2000 -18.0 12000 4.2 80 -41.0 1", &ev) == NL_XT);
    CHECK(N.xt_n == 1 && N.xt[N.xt_head].off_hz == 1500 && NEAR(N.xt[N.xt_head].dur_ms, 4.2) && NEAR(N.xt[N.xt_head].pwr_db, -41.0));
    CHECK(N.xt[N.xt_head].width_hz == 12000 && NEAR(N.xt[N.xt_head].t_s, 12.5));
    CHECK(line("XT 1 2 3", &ev) == NL_BAD);
    char l[200], hex[129];
    N.fb_rows = 0;
    const uint32_t serial = N.fb_serial;
    for (int r = 0; r < 16; r++) {
        for (int i = 0; i < 64; i++) snprintf(hex + i * 2, 3, "%02x", r == 3 && i == 5 ? 0x81 : 0);
        snprintf(l, sizeof(l), "FB %d %s", r, hex);
        CHECK(line(l, &ev) == NL_FB);
    }
    CHECK(N.fb_rows == 0xFFFF && N.fb_serial == serial + 1);
    CHECK(N.fb[1][64 + 5] == 0x81 && N.fb[1][64 + 4] == 0);
}

static void test_advert(void)
{
    node_adv_t a;
    uint8_t adv[31] = { 2, 1, 6, 17, 7 };
    memcpy(adv + 5, NODE_UUID_SERVICE, 16);
    node_advert(adv, 21, &a);
    CHECK(a.node && a.has_uuid && !a.has_status);
    const uint8_t rsp[] = { 13, 9, 'L', 'S', '-', 'N', 'O', 'D', 'E', '-', '1', 'A', '2', 'B',
                            8, 0xFF, 0xFF, 0xFF, 'L', 'S', 1, 1, 81 };
    node_advert(rsp, sizeof(rsp), &a);
    CHECK(a.node && a.has_name && a.has_status && !strcmp(a.name, "LS-NODE-1A2B") && a.job == 1 && a.wd == 1 && a.batt == 81);
    const uint8_t other[] = { 2, 1, 6, 5, 9, 'B', 'u', 'd', 's', 3, 3, 0x0f, 0x18 };
    node_advert(other, sizeof(other), &a);
    CHECK(!a.node && !strcmp(a.name, "Buds"));
    const uint8_t broken[] = { 30, 9, 'L', 'S' };
    node_advert(broken, sizeof(broken), &a);
    CHECK(!a.node);
}

static void test_helpers(void)
{
    uint32_t hz[6];
    CHECK(node_freqs("851.0125, 852.5 853", hz, 6) == 3 && hz[0] == 851012500u && hz[1] == 852500000u && hz[2] == 853000000u);
    CHECK(node_freqs("1,2,3,4,5,6,7", hz, 6) == 6);
    CHECK(node_freqs("851.0125, abc", hz, 6) == -1);
    CHECK(node_freqs("", hz, 6) == 0);
    char t[24];
    node_fmt_mhz(t, sizeof(t), 851012500u);
    CHECK(!strcmp(t, "851.0125"));
    node_fmt_mhz(t, sizeof(t), 433920000u);
    CHECK(!strcmp(t, "433.920"));
    node_fmt_mhz(t, sizeof(t), 2450000000u);
    CHECK(!strcmp(t, "2450.000"));
    uint8_t m[6];
    CHECK(node_mac("AA:bb:01:02:03:ff", m) && m[0] == 0xaa && m[5] == 0xff);
    CHECK(!node_mac("aa:bb", m));
    double v;
    CHECK(node_num("-87.25dBFS", &v) && NEAR(v, -87.25) && !node_num("x1", &v) && node_num(".5", &v) && NEAR(v, 0.5));
}

int main(void)
{
    node_init(&N);
    test_join();
    test_hi_st();
    test_watch();
    test_survey();
    test_wardrive();
    test_census_fb();
    test_advert();
    test_helpers();
    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
