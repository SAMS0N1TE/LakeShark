/* WARDRIVE's LTE cells from a sighting to the card and back: a named one gets
   WiGLE's cell row, one known by channel and PCI alone is a waypoint only, and
   the drive reads back with the same addresses. Then the older CSV. */
#include "wardrive/wd_core.h"
#include "wardrive/wd_feed.h"
#include "wardrive/wd_radio.h"
#include "wardrive/wd_replay.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char *const DIR_ = "test_wd_cells_dir";
static wd_fix_t fix;
static wd_obs_t queue[8];
static int queued;
void wd_feed_start(const bool src[WD_KINDS], int pace) { (void)src; (void)pace; }
void wd_feed_stop(void) {}
void wd_feed_pace(int pace) { (void)pace; }
bool wd_feed_has(int kind) { (void)kind; return true; }
bool wd_feed_fix(wd_fix_t *out, uint32_t now) { (void)now; *out = fix; return fix.fix; }
int wd_feed_poll(wd_obs_t *out, int cap, uint32_t now, unsigned *scans)
{
    (void)now; (void)scans;
    const int n = queued < cap ? queued : cap;
    memcpy(out, queue, sizeof(*out) * (size_t)n);
    queued = 0;
    return n;
}
bool wd_feed_spawn(void) { return false; }
bool wd_feed_worker_alive(void) { return false; }
void (wd_lock)(void) {}
void wd_lock_at(const char *site) { (void)site; }
void wd_unlock(void) {}
void *wd_feed_alloc(size_t bytes) { return calloc(1, bytes); }
void wd_feed_free(void *p) { free(p); }
bool wd_feed_card(void) { return true; }
const char *wd_feed_dir(void) { return DIR_; }
const char *wd_feed_board(void) { return "bench"; }
bool wd_feed_upload(const char *path) { (void)path; return false; }
bool wd_feed_hub(char *out, size_t cap, bool *busy) { (void)out; (void)cap; (void)busy; return false; }
/* the port of wd_radio.c: not used here */
void wd_rport_probe(int r, wd_rport_t *o) { (void)r; memset(o, 0, sizeof(*o)); }
bool wd_rport_run(int r, int job, int region, char *why, size_t n) { (void)r; (void)job; (void)region; (void)why; (void)n; return true; }
int wd_rport_poll(int r, wd_obs_t *o, int cap, uint32_t now) { (void)r; (void)o; (void)cap; (void)now; return 0; }
int wd_rport_passive(wd_obs_t *o, int cap, uint32_t now) { (void)o; (void)cap; (void)now; return 0; }
void wd_rport_start(void) {}
void wd_rport_stop(void) {}

static uint32_t now = 1000;
static void steps(int n) { while (n--) { now += 1000; fix.utc++; wd_step(now); } }

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *t = calloc(1, (size_t)n + 1);
    assert(t && fread(t, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    char *w = t;                        /* a Windows bench writes CR LF */
    for (const char *r = t; *r; r++) if (*r != '\r') *w++ = *r;
    *w = 0;
    return t;
}

static const wd_dev_t *cell(uint32_t earfcn, unsigned pci)
{
    for (int i = 0; i < wd_dev_count(); i++) {
        const wd_dev_t *e = wd_dev_at(i);
        if (e->kind == WD_CELL && wd_cell_earfcn(e->addr) == earfcn && wd_cell_pci(e->addr) == pci) return e;
    }
    return NULL;
}

int main(void)
{
#ifdef _WIN32
    mkdir(DIR_);
#else
    mkdir(DIR_, 0777);
#endif
    bool src[WD_KINDS];
    for (int k = 0; k < WD_KINDS; k++) src[k] = true;
    fix = (wd_fix_t){ .fix = true, .lat = 43.1, .lon = -71.2, .alt_m = 30, .hdop = 1.0f, .sats = 10,
                      .speed_mps = 0, .course_deg = -1, .compass_deg = -1, .utc = 1795341600u };
    assert(wd_begin(now, src, false));
    steps(8);

    /* first by channel and PCI alone, its broadcast read a moment later */
    wd_cell_t c = { .hz = 739000000u, .earfcn = 5110, .pci = 475, .dbm = -71.4f };
    wd_radio_obs_cell(&queue[0], &c, WD_RADIO_SDR);
    assert(!strcmp(queue[0].name, "LTE 5110 PCI 475") && queue[0].rssi == -71 && queue[0].freq_khz == 739000);
    wd_cell_t far_up = { .hz = 622000000u, .earfcn = 68636, .pci = 3, .dbm = -90 };        /* past 65535 */
    wd_radio_obs_cell(&queue[1], &far_up, WD_RADIO_SDR);
    wd_cell_t small = { .hz = 731500000u, .earfcn = 5035, .pci = 117, .mcc = 1, .mnc = 1, .mnc_digits = 2,
                        .tac = 9, .cell_id = 77, .dbm = -80 };
    wd_radio_obs_cell(&queue[2], &small, WD_RADIO_SDR);
    assert(!strcmp(queue[2].name, "001-01 77"));
    queued = 3;
    steps(2);
    assert(wd_stats()->total[WD_CELL] == 3 && cell(5110, 475) && !cell(5110, 475)->mcc);
    c.mcc = 310; c.mnc = 410; c.mnc_digits = 3; c.tac = 1792; c.cell_id = 23708688; c.own_earfcn = 5780;
    snprintf(c.op, sizeof(c.op), "AT&T");
    c.dbm = -70;
    wd_radio_obs_cell(&queue[0], &c, WD_RADIO_SDR);
    queued = 1;
    steps(2);
    const wd_dev_t *e = cell(5110, 475);
    assert(e && e->mcc == 310 && e->tac == 1792 && !strcmp(e->name, "AT&T 23708688"));     /* the same device, named */
    assert(wd_stats()->total[WD_CELL] == 3);
    char stem[WD_STEM];
    snprintf(stem, sizeof(stem), "%s", wd_stats()->stamp);
    wd_end(now);
    wd_request(WD_REQ_EXPORT);
    for (int i = 0; i < 50 && wd_busy(); i++) steps(1);
    assert(!wd_busy());

    char path[200];
    assert(wd_drive_path(path, sizeof(path), stem, "csv", false));
    char *t = slurp(path);
    assert(!strncmp(t, "WigleWifi-1.6,", 14));
    assert(strstr(t, "\nMAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,CurrentLongitude,AltitudeMeters,"
                     "AccuracyMeters,RCOIs,MfgrId,Type\n"));
    char *at = strstr(t, "310410_1792_23708688,\"AT&T\",LTE;310410,");
    assert(at && strstr(at, ",,5780,-70,43.1000000,-71.2000000,30.0,5.0,,,LTE\n"));
    assert(strstr(t, "00101_9_77,\"\",LTE;00101,"));          /* a two digit network keeps its zeros */
    assert(!strstr(t, "PCI"));                                   /* no row for the one with no number */
    int rows = 0;
    for (char *p = strstr(t, "Type\n") + 5; *p; p++) rows += *p == '\n';
    assert(rows == 2);
    free(t);
    assert(wd_drive_path(path, sizeof(path), stem, "gpx", false));
    t = slurp(path);
    assert(strstr(t, "<name>AT&amp;T 23708688</name><desc>LTE 5110 PCI 475 area 1792, strongest -70 dBm"));
    assert(strstr(t, "<desc>LTE 68636 PCI 3, strongest -90 dBm"));
    free(t);
    wd_drive_info_t sum;
    int r;
    snprintf(path, sizeof(path), "%s/%s/drive.txt", DIR_, stem);
    remove(path);                       /* the summary of an old drive: counted from its CSV */
    while ((r = wd_drive_summarize(stem, 512, &sum)) == 0) {}
    assert(r == 1 && sum.finds == 2);

    /* played back: the three cells, at their own addresses */
    char why[64];
    assert(wd_replay_open(stem, now, why, sizeof(why)));
    wd_replay_info_t ri;
    for (int i = 0; i < 20 && (wd_replay_info(&ri), ri.loading); i++) wd_replay_tick(now);
    for (int i = 0; i < 400 && !(wd_replay_info(&ri), ri.done); i++) wd_replay_tick(now += 200);
    assert(ri.done && wd_dev_count() == 3 && cell(5110, 475) && cell(68636, 3) && cell(5035, 117));
    wd_replay_close();

    /* a row of each format is the same find */
    static const char *const CSV[2] = {
        "aa:bb:cc:dd:ee:ff,\"Home\",[WPA2-PSK-CCMP][ESS],2026-11-22 10:00:00,6,-61,43.1,-71.2,30,5,WIFI",
        "aa:bb:cc:dd:ee:ff,\"Home\",[WPA2-PSK-CCMP][ESS],2026-11-22 10:00:00,6,2437,-61,43.1,-71.2,30,5,,,WIFI" };
    for (int i = 0; i < 2; i++) {
        char line[200], *fl[WD_CSV_FIELDS];
        snprintf(line, sizeof(line), "%s", CSV[i]);
        const int sh = wd_replay_csv_shift(wd_replay_csv_fields(line, fl, WD_CSV_FIELDS));
        assert(sh == i && !strcmp(fl[5 + sh], "-61") && !strcmp(fl[6 + sh], "43.1") && !strcmp(fl[sh ? 13 : 10], "WIFI"));
    }
    uint8_t a[6];
    assert(wd_replay_cell_addr("LTE 66436 PCI 503, strongest", a) && wd_cell_earfcn(a) == 66436 && wd_cell_pci(a) == 503);
    assert(!wd_replay_cell_addr("LTE cell, strongest -88 dBm", a) && !wd_replay_cell_addr("EARFCN 5230 PCI 7", a));
    printf("PASS: a named cell has a WiGLE row, every cell a waypoint, and the drive reads back the same\n");
    return 0;
}
