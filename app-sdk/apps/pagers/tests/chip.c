#include "../receiver.h"
#include "../history.h"
#include "lakeshark_app.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { FIRST = 929612500, SYNC = 0x7CD215D8 };
static uint32_t now, open_hz, open_sync;
static int opens, pages, have, open_baud;
static uint8_t batch[64];

/* the sentence for the status line is lap_rxwhy.c's, tested on its own */
const char *lap_rx_why(char *out,size_t n,int err,int radio) { snprintf(out,n,"error %d on %d",err,radio); return out; }
uint32_t lap_millis(void) { return now; }
int lap_radio_list(lap_radio_info_t *r,int n)
{
    assert(n >= 1);
    *r = (lap_radio_info_t){.name="SX1262",.present=true,.min_hz=150000000,.max_hz=960000000};
    return 1;
}
int lap_radio_modes(int r,lap_radio_modes_t *m)
{
    assert(r == 0);
    *m = (lap_radio_modes_t){.size=sizeof(*m),.version=1,.modes=LAP_MODE_LORA|LAP_MODE_FSK};
    return 0;
}
int lap_packet_open(int r,const lap_packet_config_t *c)
{
    assert(r == 0 && c->modulation == LAP_MOD_FSK && c->sync_bits == 32 && c->payload_bytes == 64 && !c->crc);
    open_hz = (uint32_t)c->frequency_hz;
    open_sync = c->sync_word;
    open_baud = (int)c->bitrate;
    ++opens;
    return 7;
}
int lap_packet_read(int h,void *d,size_t n,lap_packet_meta_t *m)
{
    assert(h == 7 && n >= sizeof(batch));
    if (open_hz != FIRST || open_sync != ~(uint32_t)SYNC || !have) return LAP_RX_EAGAIN;
    --have;
    memcpy(d,batch,sizeof(batch));
    m->rssi_tenths_dbm = -873;
    m->length = sizeof(batch);
    return sizeof(batch);
}
void lap_packet_close(int h) { assert(h == 7); }
int lap_settings_get(const char *k,void *d,size_t n) { return -6; }
int lap_settings_set(const char *k,const void *d,size_t n) { return 0; }
void pager_history_add(const lap_pager_page_t *p,uint32_t hz,unsigned flags)
{
    assert(hz == FIRST && (flags & PAGER_FROM_CHIP) && p->address == 123456 && p->baud == 1200);
    assert(!strcmp(p->text,"TABLE READY"));
    ++pages;
}
int lap_rx_open(int r,const lap_rx_config_t *c) { assert(0); return -6; }
int lap_rx_state(int h) { assert(0); return -6; }
int lap_rx_tune(int h,uint64_t hz) { assert(0); return -6; }
int lap_rx_read(int h,int16_t *out,int max,lap_iq_meta_t *m) { assert(0); return -6; }
void lap_rx_close(int h) { assert(0); }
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

int main(int argc,char **argv)
{
    assert(argc == 2);
    FILE *f = fopen(argv[1],"rb");
    assert(f && fread(batch,1,sizeof(batch),f) == sizeof(batch));
    fclose(f);
    pager_rx_enter();
    have = 1;
    for (now = 0; now < 4000 && !pages; now += 50) pager_rx_tick();
    assert(pages == 1 && opens == 2 && open_baud == 1200 && pager_rx.chip && pager_rx.inverted);
    assert(pager_plan[0].holds == 1 && pager_rx.peak_db == -87);
    for (; now < 9000; now += 50) pager_rx_tick();
    assert(pages == 1 && pager_rx.index > 0 && !pager_rx.holding);
    pager_rx_leave();
    assert(!pager_rx.chip);
    return 0;
}
