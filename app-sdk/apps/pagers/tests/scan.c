/* Feed the production AUTO loop one SDK-sized block per tick. */
#include "../receiver.h"
#include "../history.h"
#include "lakeshark_app.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { RATE = 125000, FIRST = 929612500 };
static uint32_t now, freq;
static FILE *capture;
static uint64_t samples;
static int pages, tunes;
static bool available;
static int16_t block[4096];

/* the sentence for the status line is lap_rxwhy.c's, tested on its own */
const char *lap_rx_why(char *out,size_t n,int err,int radio) { snprintf(out,n,"error %d on %d",err,radio); return out; }
uint32_t lap_millis(void) { return now; }
int lap_radio_list(lap_radio_info_t *r,int n)
{
    assert(n >= 1);
    *r = (lap_radio_info_t){.name="IQ",.present=true,.features=LAP_RXF_IQ,
        .max_hz=1000000000,.min_rate=RATE,.max_rate=RATE};
    return 1;
}
int lap_rx_open(int r,const lap_rx_config_t *c)
{
    assert(r == 0 && c->rate_hz == RATE);
    freq = (uint32_t)c->center_hz;
    return 1;
}
int lap_rx_state(int h) { assert(h == 1); return LAP_RX_RUNNING; }
int lap_rx_tune(int h,uint64_t hz)
{
    assert(h == 1);
    ++tunes;
    freq = (uint32_t)hz;
    return 0;
}
int lap_rx_read(int h,int16_t *out,int max,lap_iq_meta_t *m)
{
    assert(h == 1 && max == 2048);
    if (!available) return 0;
    available = false;
    int got = (int)fread(block,4,2048,capture);
    memset(block+2*got,0,(2048-got)*4);
    memcpy(out,block,sizeof(block));
    *m = (lap_iq_meta_t){samples, freq, RATE, 0};
    samples += 2048;
    return 2048;
}
void pager_history_add(const lap_pager_page_t *page,uint32_t hz,unsigned flags)
{
    assert(hz == FIRST && flags == 0 && page->address == 123456 && !strcmp(page->text,"TABLE READY"));
    ++pages;
}
void lap_rx_close(int h) { assert(h == 1); }
int lap_rx_gain(int h,int g) { return -6; }
int lap_rx_rate(int h,uint32_t r) { return -6; }
int lap_rx_spectrum(int h,float *db,int n,uint32_t *seq) { return -6; }
int lap_rx_status(int h,lap_rx_status_t *s) { return -6; }
int lap_rx_channel_open(int h,const lap_channel_config_t *c) { return -6; }
int lap_rx_channel_read(int c,int16_t *iq,int n,lap_iq_meta2_t *m,size_t s) { return -6; }
void lap_rx_channel_close(int c) { assert(0); }
int lap_replay_open(const char *s) { return -6; }
int lap_replay_status(int h,lap_record_status_t *s) { return -6; }
void lap_replay_close(int h) { assert(0); }
int lap_radio_modes(int r,lap_radio_modes_t *m) { (void)r; (void)m; return -6; }
int lap_packet_open(int r,const lap_packet_config_t *c) { assert(0); return -6; }
int lap_packet_read(int h,void *d,size_t n,lap_packet_meta_t *m) { assert(0); return -6; }
void lap_packet_close(int h) { assert(0); }
int lap_settings_get(const char *k,void *d,size_t n) { return -6; }
int lap_settings_set(const char *k,const void *d,size_t n) { return 0; }

int main(int argc,char **argv)
{
    assert(argc == 2);
    capture = fopen(argv[1],"rb");
    assert(capture);
    pager_rx_enter();
    /* 1.8 seconds quiet, followed by two complete POCSAG pages. The preamble
       straddles the 2 s probe boundary. The second page refreshes the hang. */
    while (samples < RATE*7u) {
        available = true;
        now = (uint32_t)(samples*1000/RATE);
        pager_rx_tick();
        if (now >= 2000 && now <= 5500) assert(!tunes && pager_rx.holding);
    }
    assert(tunes == 1 && pages == 2 && pager_plan[0].pages == 2 && pager_plan[0].holds == 1);
    pager_rx_leave();
    fclose(capture);
    return 0;
}
