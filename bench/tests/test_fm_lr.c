#include "ls_test.h"
#include "fm_lr_dsp.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#define PI 3.14159265358979323846
static fm_lr_dsp_t lr;
static fm_dsp_t fm;
static uint32_t rng = 123;
static int16_t noise(void) { rng = rng*1664525u+1013904223u; return (int16_t)(rng>>16); }
static void pack(uint8_t *p, int16_t i, int16_t q) {
    p[0]=(uint16_t)i; p[1]=(uint16_t)i>>8; p[2]=(uint16_t)q; p[3]=(uint16_t)q>>8;
}
static double phase;
static int samples;
static int run_block(int kind, int16_t *pcm, int *open)
{
    uint8_t iq[1280]; float demod[84];
    for(int n=0;n<320;n++,samples++) {
        phase += 2*PI*3000/125000*sin(2*PI*1000*samples/125000.0);
        pack(iq+4*n,kind ? noise() : (int16_t)(18000*cos(phase)),
                       kind ? noise() : (int16_t)(18000*sin(phase)));
    }
    int nd=fm_lr_demod(&lr,&fm,iq,sizeof(iq),demod,84);
    *open=fm_nfm_squelch(&fm,30,nd);
    return fm_demod_to_audio(&fm,demod,nd,pcm,44);
}
LS_CASE(lr_nfm_tone_125k_to_16k_both_channels)
{
    for(unsigned channel=12500;channel<=25000;channel*=2) {
        fm_lr_init(&lr,channel); fm_dsp_init(&fm); phase=0; samples=0;
        double ss=0,cc=0,power=0; int used=0,total=0,open=0;
        for(int b=0;b<800;b++) {
            int16_t pcm[44]; int n=run_block(0,pcm,&open);
            for(int k=0;k<n;k++,total++) if(total>=8000 && used<16000) {
                double a=2*PI*1000*used/16000;
                ss+=pcm[k]*sin(a); cc+=pcm[k]*cos(a); power+=(double)pcm[k]*pcm[k]; used++;
            }
        }
        double signal=2*(ss*ss+cc*cc)/used;
        double snr=10*log10(signal/(power-signal));
        printf("channel %u: %d samples, tone SNR %.2f dB\n",channel,total,snr);
        LS_EQ_INT(16000,used); LS_CHECK(abs(total-32768)<=1);
        LS_CHECK(snr>22); LS_CHECK(open);
    }
}
LS_CASE(lr_noise_squelch_closes_and_carrier_reopens)
{
    for(unsigned channel=12500;channel<=25000;channel*=2) {
        fm_lr_init(&lr,channel); fm_dsp_init(&fm); int open=0; int16_t pcm[44];
        for(int b=0;b<400;b++) run_block(0,pcm,&open);
        LS_CHECK(open);
        for(int b=0;b<500;b++) run_block(1,pcm,&open);
        printf("channel %u noise %.3f open %d\n",channel,fm.demod_noise,open);
        LS_CHECK(!open);
        for(int b=0;b<400;b++) run_block(0,pcm,&open);
        LS_CHECK(open);
    }
}
LS_CASE(lr_gap_reset_matches_fresh_receiver)
{
    fm_lr_init(&lr,25000); fm_dsp_init(&fm); int open=0; int16_t pcm[44];
    for(int b=0;b<100;b++) run_block(0,pcm,&open);
    fm_lr_reset(&lr); fm_dsp_init(&fm);
    fm_lr_dsp_t clean; fm_dsp_t clean_fm;
    fm_lr_init(&clean,25000); fm_dsp_init(&clean_fm);
    LS_CHECK(!memcmp(&lr,&clean,sizeof(lr)));
    LS_CHECK(!memcmp(&fm,&clean_fm,sizeof(fm)));
    LS_CHECK(!fm.squelch_is_open); LS_CHECK(fm.squelch_settle_samples>0);
}
/* The SX1262's sign I/Q as sx126x_sign_iq.inc makes it: signs at 250 kS/s
   with the carrier a sixteenth of that off centre, twenty votes each, mixed
   down, third-order CIC to 31250. Any level but the sign is gone. */
static double gauss(void)
{
    double s=0; for(int k=0;k<12;k++) s+=(uint16_t)noise()/65536.0;
    return s-6;
}
static struct { int32_t sum[2][3],comb[2][3]; unsigned at; double carrier; } sx;
static void sx_pair(double amp,double dphase,uint8_t *out)
{
    for(int k=0;k<8;k++,sx.at++) {
        sx.carrier += dphase/8 + 2*PI/16;
        const int i=amp*cos(sx.carrier)+gauss()>0?20:-20, q=amp*sin(sx.carrier)+gauss()>0?20:-20;
        const int c=(int)lround(256*cos(2*PI*(sx.at%16)/16)), s=(int)lround(256*sin(2*PI*(sx.at%16)/16));
        const int mixed[2]={i*c+q*s,q*c-i*s};
        for(int a=0;a<2;a++) { sx.sum[a][0]+=mixed[a]; sx.sum[a][1]+=sx.sum[a][0]; sx.sum[a][2]+=sx.sum[a][1]; }
    }
    int16_t v[2];
    for(int a=0;a<2;a++) {
        int32_t x=sx.sum[a][2];
        for(int j=0;j<3;j++) { const int32_t old=sx.comb[a][j]; sx.comb[a][j]=x; x=(int32_t)((uint32_t)x-(uint32_t)old); }
        v[a]=(int16_t)(x>>7);
    }
    pack(out,v[0],v[1]);
}
/* 80 pairs in, a 1 kHz tone at 3 kHz deviation, amp over the noise in 250 kHz. */
static int sx_run(double amp,int16_t *pcm,int *open)
{
    uint8_t iq[320]; float demod[84];
    for(int n=0;n<80;n++,samples++) sx_pair(amp,2*PI*3000/31250*sin(2*PI*1000*samples/31250.0),iq+4*n);
    const int nd=fm_lr_demod(&lr,&fm,iq,sizeof(iq),demod,84);
    *open=fm_nfm_squelch(&fm,30,nd);
    return fm_demod_to_audio(&fm,demod,nd,pcm,44);
}
LS_CASE(sx_sign_iq_carries_nfm_and_its_squelch)
{
    for(unsigned channel=12500;channel<=25000;channel*=2) {
        const double amps[]={10,1};          /* loud, then equal to the noise in 250 kHz */
        for(int a=0;a<2;a++) {
            memset(&sx,0,sizeof(sx)); fm_sx_init(&lr,channel); fm_dsp_init(&fm); samples=0;
            double ss=0,cc=0,power=0; int used=0,total=0,open=0;
            for(int b=0;b<800;b++) {
                int16_t pcm[44]; const int n=sx_run(amps[a],pcm,&open);
                for(int k=0;k<n;k++,total++) if(total>=8000 && used<16000) {
                    const double w=2*PI*1000*used/16000;
                    ss+=pcm[k]*sin(w); cc+=pcm[k]*cos(w); power+=(double)pcm[k]*pcm[k]; used++;
                }
            }
            const double signal=2*(ss*ss+cc*cc)/used, snr=10*log10(signal/(power-signal));
            printf("SX %u amp %.0f: tone SNR %.1f dB noise %.3f open %d\n",channel,amps[a],snr,fm.demod_noise,open);
            LS_CHECK(abs(total-32768)<=1); LS_CHECK(open); LS_CHECK(snr>(a?10:20));
            for(int b=0;b<500;b++) { int16_t pcm[44]; sx_run(0,pcm,&open); }
            printf("SX %u dead air: noise %.3f open %d\n",channel,fm.demod_noise,open);
            LS_CHECK(!open); LS_CHECK(fm.demod_noise>0.8f && fm.demod_noise<1.2f);
        }
    }
}
LS_CASE(sx_range_and_modes)
{
    LS_CHECK(!fm_sx_supported(149999999,FM_MODE_LISTEN));
    LS_CHECK(fm_sx_supported(150000000,FM_MODE_LISTEN));
    LS_CHECK(fm_sx_supported(960000000,FM_MODE_FLEX));
    LS_CHECK(!fm_sx_supported(960000001,FM_MODE_LISTEN));
    LS_CHECK(fm_sx_supported(162550000,FM_MODE_SAME));
    LS_CHECK(fm_sx_supported(152600000,FM_MODE_POCSAG));
    LS_CHECK(!fm_sx_supported(144390000,FM_MODE_APRS));     /* below the chip */
    LS_CHECK(fm_sx_supported(162000000,FM_MODE_AIS));
    LS_CHECK(!fm_sx_supported(460000000,FM_MODE_AM));       /* signs carry no envelope */
    LS_CHECK(!fm_sx_supported(460000000,FM_MODE_ACARS));
    LS_CHECK(!fm_sx_supported(460000000,FM_MODE_WFM));
}
LS_CASE(lr_range_and_modes)
{
    /* The receiver path needs a lock, not just an accepted tune command. */
    LS_CHECK(!fm_lr_supported(83999999,FM_MODE_LISTEN));
    LS_CHECK(fm_lr_supported(91000000,FM_MODE_LISTEN));
    LS_CHECK(fm_lr_supported(91000000,FM_MODE_WFM));
    LS_CHECK(!fm_lr_supported(87499999,FM_MODE_WFM));
    LS_CHECK(fm_lr_supported(87500000,FM_MODE_WFM));
    LS_CHECK(fm_lr_supported(108000000,FM_MODE_WFM));
    LS_CHECK(!fm_lr_supported(108000001,FM_MODE_WFM));
    LS_CHECK(fm_lr_supported(152600000,FM_MODE_POCSAG));   /* pagers ride the I/Q too */
    LS_CHECK(fm_lr_supported(131550000,FM_MODE_ACARS));
    LS_CHECK(fm_lr_supported(127500000,FM_MODE_AM));
    LS_CHECK(fm_lr_supported(162000000,FM_MODE_AIS));       /* both channels fit 125 kS/s */
    LS_CHECK(!fm_lr_supported(2740000001u,FM_MODE_LISTEN));
    LS_CHECK(!fm_lr_supported(84000000,FM_MODE_LISTEN));
    LS_CHECK(!fm_lr_supported(84600000,FM_MODE_AM));
    LS_CHECK(!fm_lr_supported(84999999,FM_MODE_LISTEN));
    LS_CHECK(fm_lr_supported(85000000,FM_MODE_LISTEN));
    LS_CHECK(fm_lr_supported(144000000,FM_MODE_LISTEN));
    LS_CHECK(fm_lr_supported(1200000000,FM_MODE_LISTEN));
    LS_CHECK(fm_lr_supported(2740000000u,FM_MODE_LISTEN));
}

LS_CASE(lr_speaker_endpoints_on_iq16)
{
    uint8_t data[1280];
    float disc[84];
    int16_t pcm[44];
    const char *path = getenv("FM_LR_IQ16");
    for (int am = 0; am < 2; am++) {
        FILE *fp = path ? fopen(path, "rb") : NULL;
        if (path && !fp) { LS_CHECK(fp != NULL); return; }
        fm_lr_init(&lr, 25000);
        fm_dsp_init(&fm);
        for (int b = 0; b < 64; b++) {
            if (fp) LS_EQ_INT(sizeof(data), fread(data, 1, sizeof(data), fp));
            else for (int i = 0; i < 320; i++) pack(data + 4*i, noise(), noise());
            const int sql = b % 2 ? 0 : 100;
            if (am) {
                LS_CHECK(fm_lr_demod_am(&lr, &fm, data, sizeof(data), pcm, 44) > 0);
                LS_EQ_INT(sql == 0, fm_level_squelch(fm.iq_peak, sql));
            } else {
                int n = fm_lr_demod(&lr, &fm, data, sizeof(data), disc, 84);
                LS_EQ_INT(sql == 0, fm_nfm_squelch(&fm, sql, n));
            }
        }
        if (fp) fclose(fp);
    }
}
