/* SPDX-License-Identifier: GPL-3.0-only
 * One FM receiver from channel I/Q to speaker audio. The onboard radio has
 * one and the USB receiver has another. Audio waits 40 ms, so a burst of
 * noise at the end of a call is dropped before anyone hears it. */
enum { EAR_LAG=640, AUDIO=544 };
typedef struct {
    star_rx_t rx;
    bool carrier,signal,passing;
    unsigned hang,fade,held;
    int hot,heard;
    float quality;
    int16_t lag[EAR_LAG+AUDIO];
} ear_t;
static void ear_reset(ear_t *e) { memset(e,0,sizeof *e);star_rx_init(&e->rx); }
/* Returns samples to play from out, 0 while closed. */
static int ear_fm(ear_t *e,const int16_t *iq,int n,unsigned rate,int sql,int tone,int16_t *out) {
    const int got=star_rx_process(&e->rx,iq,n,rate,e->lag+e->held,AUDIO);
    e->quality=star_rx_quality_db(&e->rx);
    e->signal=star_rx_carrier(&e->rx,sql?sql:1,e->carrier);
    e->carrier=e->signal;
    e->hot=e->signal?e->hot<3?e->hot+1:3:0;
    e->heard=star_rx_ctcss_heard(&e->rx);
    if(e->signal && (e->hot>=2 || e->hang)) e->hang=rate/25;
    else if(!e->signal) e->hang=e->hang>(unsigned)n?e->hang-n:0;
    const bool pass=(e->hang || !sql) && (!tone || tone==e->heard);
    if(!pass) {
        if(e->passing && tone && !e->hang) star_rx_tone_reset(&e->rx);
        /* Keep the newest audio, so a call that opens has its first word. */
        unsigned all=e->held+got,keep=all<EAR_LAG?all:EAR_LAG;
        memmove(e->lag,e->lag+all-keep,keep*sizeof *e->lag);
        e->held=keep;e->passing=false;e->fade=0;
        return 0;
    }
    e->passing=true;
    unsigned all=e->held+got,play=all>EAR_LAG?all-EAR_LAG:0;
    if(play>AUDIO) play=AUDIO;
    memcpy(out,e->lag,play*sizeof *out);
    e->held=all-play;
    memmove(e->lag,e->lag+play,e->held*sizeof *e->lag);
    for(unsigned k=0;k<play && e->fade<64;k++) out[k]=(int16_t)((int)out[k]*(int)++e->fade/64);
    return (int)play;
}
