/* LTE cell search on radio B (`lrb cell`, `lrb cellscan`), ported from
   lr2021-sdr's cell.c (research/dual-lr/CELL.md). Needs radio B's SPI at
   16 MHz: 576 kS/s IQ8 is 1.15 MB/s. Radio A keeps running its own app. */
/* LTE cell search on an LR2021: `cell <MHz> [a|b] [gN] [rKSPS] [cCODE]` and
 * `cellscan <from MHz> <to MHz> [step kHz] [a|b] [gN] [rKSPS] [cCODE] [pPMR]`.
 *
 * Source 0 (raw route 1) streams IQ8 behind an FSK channel filter (default
 * 576 kS/s, code 17 = 513 kHz, what 16 MHz SPI carries on jumper wires). LTE's
 * PSS and SSS sit on the 62 subcarriers around the carrier centre every 5 ms;
 * only the subcarriers inside the filter are used (|f| < 0.95 x filter/2).
 *
 * Detection: the PSS correlation metric |c|^2 / (E_window x E_ref) for each
 * of the three roots is folded over every 5 ms period in the capture (5
 * bursts in 25 ms) and judged by peak-to-mean ratio (PMR) over one period.
 * CFO comes from the two halves of the correlation, averaged over bursts.
 * SSS: the symbol before each PSS (FDD, normal CP), equalized with that
 * burst's PSS channel, tested against 168 N_ID1 x 2 half-frame hypotheses
 * with the half alternating burst to burst; magnitudes summed over bursts.
 * PCI = 3 x N_ID1 + N_ID2. 36.211 6.11.1 and 6.11.2. */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <math.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"

#define MAXS 26000u
#define MAXSYM 70
static float FS=576000.0f; static int SYM=38; static unsigned NSAMP=14515, SKIP=1728, PER=2880; static uint8_t fcode=17;
static float lim_hz=240000.0f;
#define SYM_EXACT (FS/15000.0f)
#define CP_NORMAL (4.6875e-6f*FS)

static int8_t *raw; static size_t raw_bytes, raw_cap;
static float *xr, *xi, *win, *met;
static float pss_f[62]; static bool use_sc[62];
static float pref_r[3][MAXSYM], pref_i[3][MAXSYM], pref_e[3];
static float pd_r[3][62], pd_i[3][62];
static float tables_fs, tables_lim, tables_off=-1, tab_off;

static float filter_hz(uint8_t code)
{
    switch(code) { case 16: return 1025641; case 144: return 888889; case 152: return 666667; case 17: return 512821;
                   case 25: return 384615; case 8: return 1538462; case 136: return 1333333; default: return FS*0.8f; }
}
static void make_tables(void)
{
    if(tables_fs==FS && tables_lim==lim_hz && tables_off==tab_off) return;
    static const int roots[3]={25,29,34};
    for(int n=0;n<62;n++) { pss_f[n]=(float)(n<31?n-31:n-30)*15000.0f; use_sc[n]=fabsf(pss_f[n]+tab_off)<lim_hz; }
    for(int r=0;r<3;r++) {
        const int u=roots[r];
        for(int n=0;n<62;n++) {
            const double a=n<31? -M_PI*u*n*(n+1)/63.0 : -M_PI*u*(n+1)*(n+2)/63.0;
            pd_r[r][n]=(float)cos(a); pd_i[r][n]=(float)sin(a);
        }
        float e=0;
        for(int m=0;m<SYM;m++) {
            double sr=0, si=0;
            for(int n=0;n<62;n++) {
                if(!use_sc[n]) continue;
                const double ph=2*M_PI*pss_f[n]*m/FS, c=cos(ph), s=sin(ph);
                sr+=pd_r[r][n]*c - pd_i[r][n]*s;
                si+=pd_r[r][n]*s + pd_i[r][n]*c;
            }
            pref_r[r][m]=(float)sr; pref_i[r][m]=(float)si; e+=(float)(sr*sr+si*si);
        }
        pref_e[r]=e;
    }
    tables_fs=FS; tables_lim=lim_hz; tables_off=tab_off;
}
static bool sink(void *ctx,const uint8_t *d,size_t n,uint64_t first)
{
    (void)ctx; (void)first;
    if(raw_bytes+n>raw_cap) n=raw_cap-raw_bytes;
    memcpy(raw+raw_bytes,d,n); raw_bytes+=n;
    return raw_bytes<raw_cap;
}
static void dft62(int s,float frac,float *outr,float *outi)
{
    for(int n=0;n<62;n++) {
        if(!use_sc[n]) { outr[n]=outi[n]=0; continue; }
        const float w=-2.0f*(float)M_PI*pss_f[n]/FS;
        float ar=0, ai=0;
        for(int m=0;m<SYM;m++) {
            const float c=cosf(w*m), si=sinf(w*m);
            ar+=xr[s+m]*c - xi[s+m]*si;
            ai+=xr[s+m]*si + xi[s+m]*c;
        }
        const float p=2.0f*(float)M_PI*pss_f[n]*(-frac)/FS, c=cosf(p), si=sinf(p);
        outr[n]=ar*c - ai*si; outi[n]=ar*si + ai*c;
    }
}
static void sss_seq(int n1,int n2,int half,float *d)
{
    static int st[31], ct[31], zt[31]; static bool init;
    if(!init) {
        int x[36];
        x[0]=x[1]=x[2]=x[3]=0; x[4]=1; for(int i=0;i<26;i++) x[i+5]=(x[i+2]+x[i])&1; for(int i=0;i<31;i++) st[i]=1-2*x[i];
        x[0]=x[1]=x[2]=x[3]=0; x[4]=1; for(int i=0;i<26;i++) x[i+5]=(x[i+3]+x[i])&1; for(int i=0;i<31;i++) ct[i]=1-2*x[i];
        x[0]=x[1]=x[2]=x[3]=0; x[4]=1; for(int i=0;i<26;i++) x[i+5]=(x[i+4]+x[i+2]+x[i+1]+x[i])&1; for(int i=0;i<31;i++) zt[i]=1-2*x[i];
        init=true;
    }
    const int qp=n1/30, q=(n1+qp*(qp+1)/2)/30, mp=n1+q*(q+1)/2, m0=mp%31, m1=(m0+mp/31+1)%31;
    for(int n=0;n<31;n++) {
        const int s0=st[(n+m0)%31], s1=st[(n+m1)%31];
        const int c0=ct[(n+n2)%31], c1=ct[(n+n2+3)%31];
        const int z0=zt[(n+(m0%8))%31], z1=zt[(n+(m1%8))%31];
        if(!half) { d[2*n]=(float)(s0*c0); d[2*n+1]=(float)(s1*c1*z0); }
        else      { d[2*n]=(float)(s1*c0); d[2*n+1]=(float)(s0*c1*z1); }
    }
}
typedef struct { int nid2, nid1, half, pci, t, bursts; float pmr, metric, cfo, sss_ratio, dbfs, dfine; } cell_hit;
static bool skip_weak_sss; static int corr_stride=1;

static int capture(int radio,uint32_t hz,int gain)
{
    lr2021_iq_rx rx=lrb_dev()->rx;
    rx.frequency_hz=hz; rx.route=LR2021_IQ_ROUTE_SOURCE0; rx.input_code=fcode; rx.rate_hz=(uint32_t)FS; rx.gain_step=(uint8_t)gain;
    uint16_t errs=0;
    (void)errs; (void)radio;
    int e=lrb_configure(&rx);
    if(e) return e;
    raw_bytes=0; raw_cap=(size_t)(SKIP+NSAMP)*2u;
    static uint8_t stage[3072];
    lr2021_iq_session s={0};
    s.duration_ms=(unsigned)((SKIP+NSAMP)*1000.0f/FS)+8u; s.fifo_capacity=1024; s.max_read=1020; s.check_bytes=2040;
    s.buffer=stage; s.buffer_size=sizeof(stage);
    lr2021_iq_result res;
    /* 1.15 MB/s at 16 MHz leaves little service margin on radio B: a capture
       that overflows the FIFO (an interrupt or the other core's bus traffic)
       is simply taken again. */
    for(int tries=0; tries<3; tries++) {
        raw_bytes=0;
        e=lr2021_iq_stream_session(lrb_hal(),&s,sink,NULL,&res);
        if(raw_bytes>=raw_cap) return 0;
        if(e!=LR2021_IQ_DATA) break;
    }
    return e?e:-10;
}
static float corr_at(int r,int t)
{
    float cr=0, ci=0;
    for(int m=0;m<SYM;m++) { cr+=xr[t+m]*pref_r[r][m]+xi[t+m]*pref_i[r][m]; ci+=xi[t+m]*pref_r[r][m]-xr[t+m]*pref_i[r][m]; }
    return (cr*cr+ci*ci)/(win[t]*pref_e[r]+1e-9f);
}
static bool analyze(cell_hit *h)
{
    float pw=0;
    for(unsigned k=0;k<NSAMP;k++) { xr[k]=raw[2*(SKIP+k)]; xi[k]=raw[2*(SKIP+k)+1]; pw+=xr[k]*xr[k]+xi[k]*xi[k]; }
    if(tab_off!=0.0f) {
        /* carrier assumed at tune + tab_off: move it to 0 (phasor recurrence, renormalized every 1024) */
        const float w=-2.0f*(float)M_PI*tab_off/FS, cw=cosf(w), sw=sinf(w);
        float pr=1, pi=0;
        for(unsigned k=0;k<NSAMP;k++) {
            const float r=xr[k]*pr-xi[k]*pi; xi[k]=xr[k]*pi+xi[k]*pr; xr[k]=r;
            const float t=pr*cw-pi*sw; pi=pr*sw+pi*cw; pr=t;
            if((k&1023)==1023) { const float m=1.0f/sqrtf(pr*pr+pi*pi); pr*=m; pi*=m; }
        }
    }
    h->dbfs=10.0f*log10f(pw/NSAMP/(127.0f*127.0f)+1e-12f);
    float e=0;
    for(int m=0;m<SYM;m++) e+=xr[m]*xr[m]+xi[m]*xi[m];
    for(unsigned t=0;t+SYM<NSAMP;t++) { win[t]=e; e+=xr[t+SYM]*xr[t+SYM]+xi[t+SYM]*xi[t+SYM]-xr[t]*xr[t]-xi[t]*xi[t]; }
    const int K=(int)((NSAMP-SYM-1)/PER);
    h->bursts=K;
    float bestpmr=0, bestavg=0; int bt=-1, br=-1;
    const unsigned st=corr_stride>1?2u:1u;
    for(int r=0;r<3;r++) {
        for(unsigned t=0;t+SYM<NSAMP;t+=st) met[t]=corr_at(r,(int)t);
        float sum=0, best=0; int tb=-1;
        for(unsigned t=0;t<PER;t+=st) {
            float s=0; for(int k=0;k<K;k++) s+=met[t+k*PER];
            sum+=s; if(s>best) { best=s; tb=(int)t; }
        }
        const float pmr=best/(sum/(PER/st)+1e-12f);
        if(st>1 && tb>=0) for(int d=-1;d<=1;d+=2) {
            const int tt=tb+d;
            if(tt<0 || tt>=(int)PER) continue;
            float s=0; for(int k=0;k<K;k++) s+=corr_at(r,tt+k*(int)PER);
            if(s>best) { best=s; tb=tt; }
        }
        if(pmr>bestpmr) { bestpmr=pmr; bt=tb; br=r; bestavg=best/K; }
    }
    h->pmr=bestpmr; h->metric=bestavg; h->nid2=br; h->t=bt; h->nid1=-1;
    if(bt<0) return false;
    if(skip_weak_sss && bestpmr<8.0f) return true;
    /* CFO averaged over bursts */
    float pr_=0, pi_=0;
    for(int k=0;k<K;k++) {
        const int t=bt+k*(int)PER;
        float ar=0, ai=0, b_r=0, bi=0;
        for(int m=0;m<SYM;m++) {
            const float cr=xr[t+m]*pref_r[br][m]+xi[t+m]*pref_i[br][m], ci=xi[t+m]*pref_r[br][m]-xr[t+m]*pref_i[br][m];
            if(m<SYM/2) { ar+=cr; ai+=ci; } else { b_r+=cr; bi+=ci; }
        }
        pr_+=b_r*ar+bi*ai; pi_+=bi*ar-b_r*ai;
    }
    h->cfo=atan2f(pi_,pr_)/(2.0f*(float)M_PI*(SYM/2)/FS);
    for(unsigned k=0;k<NSAMP;k++) {
        const float p=-2.0f*(float)M_PI*h->cfo*k/FS, c=cosf(p), s=sinf(p);
        const float r=xr[k]*c - xi[k]*s; xi[k]=xr[k]*s + xi[k]*c; xr[k]=r;
    }
    /* What the halves left: the PSS repeats every 5 ms to the tower's clock,
       so burst-to-burst phase gives the rest to ~1 Hz, modulo 200 Hz. The
       halves alone scatter by +-150 Hz from capture to capture. */
    h->dfine=0.0f;
    if(K>=2) {
        float qr=0, qi=0, lr=0, li=0;
        for(int k=0;k<K;k++) {
            const int t=bt+k*(int)PER;
            float cr=0, ci=0;
            for(int m=0;m<SYM;m++) { cr+=xr[t+m]*pref_r[br][m]+xi[t+m]*pref_i[br][m]; ci+=xi[t+m]*pref_r[br][m]-xr[t+m]*pref_i[br][m]; }
            if(k) { qr+=cr*lr+ci*li; qi+=ci*lr-cr*li; }
            lr=cr; li=ci;
        }
        h->dfine=atan2f(qi,qr)/(2.0f*(float)M_PI*(float)PER/FS);
    }
    /* SSS over bursts */
    static float yr[8][62];
    int used=0;
    for(int k=0;k<K && used<8;k++) {
        const int tp=bt+k*(int)PER;
        const float ts=(float)tp-(SYM_EXACT+CP_NORMAL);
        if(ts<1) continue;
        const int si=(int)floorf(ts+0.5f);
        float pr[62], pi[62], sr[62], sii[62];
        dft62(tp,0.0f,pr,pi);
        dft62(si,(float)si-ts,sr,sii);
        for(int n=0;n<62;n++) {
            const float hr=pr[n]*pd_r[br][n]+pi[n]*pd_i[br][n], hi=pi[n]*pd_r[br][n]-pr[n]*pd_i[br][n];
            yr[used][n]=sr[n]*hr+sii[n]*hi;
        }
        used++;
    }
    if(!used) return true;
    float b1=0, b2=0; int bn=-1, bh=0;
    float d0[62], d1[62];
    for(int n1=0;n1<168;n1++) {
        sss_seq(n1,br,0,d0); sss_seq(n1,br,1,d1);
        for(int h0=0;h0<2;h0++) {
            float tot=0;
            for(int k=0;k<used;k++) {
                const float *d=((h0+k)&1)?d1:d0;
                float acc=0; for(int n=0;n<62;n++) acc+=yr[k][n]*d[n];
                tot+=fabsf(acc);
            }
            if(tot>b1) { b2=b1; b1=tot; bn=n1; bh=h0; } else if(tot>b2) b2=tot;
        }
    }
    h->nid1=bn; h->half=bh; h->sss_ratio=b2>0?b1/b2:0; h->pci=bn>=0?3*bn+br:-1;
    return true;
}
static bool ensure_mem(void)
{
    make_tables();
    if(!raw) raw=heap_caps_malloc(MAXS*2u+4096u,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!xr) xr=ls_mem_plain(heap_caps_malloc(MAXS*sizeof(float),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!xi) xi=ls_mem_plain(heap_caps_malloc(MAXS*sizeof(float),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!win) win=ls_mem_plain(heap_caps_malloc(MAXS*sizeof(float),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!met) met=ls_mem_plain(heap_caps_malloc(MAXS*sizeof(float),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    return raw && xr && xi && win && met;
}
static void print_hit(uint32_t hz,const cell_hit *h,unsigned ms)
{
    printf("cell %.1f MHz: dBFS %.1f root %d PMR %.1f metric %.3f bursts %d cfo %+.0f Hz (5 ms phase %+.1f mod 200)",hz/1e6,h->dbfs,h->nid2,h->pmr,h->metric,h->bursts,h->cfo,
           fmodf(fmodf(h->cfo+h->dfine+100.0f,200.0f)+200.0f,200.0f)-100.0f);
    if(h->nid1>=0) printf(" | SSS N_ID1 %d half %d ratio %.2f -> PCI %d",h->nid1,h->half,h->sss_ratio,h->pci);
    printf(" (%u ms)\n",ms);
}
static void rate_set(unsigned r,int c,float ms)
{
    FS=r*1000.0f; fcode=(uint8_t)c; SYM=(int)(FS/15000.0f); if(SYM>MAXSYM) SYM=MAXSYM;
    NSAMP=(unsigned)(FS*ms/1000.0f); SKIP=(unsigned)(FS*0.003f); PER=(unsigned)(FS/200.0f+0.5f);
    if(SKIP+NSAMP>MAXS) NSAMP=MAXS-SKIP;
    float f=filter_hz(fcode)*0.5f*0.95f; if(f>FS*0.5f*0.95f) f=FS*0.5f*0.95f;
    lim_hz=f;
}
static void set_rate(int argc,char **argv,int first)
{
    unsigned r=576; int c=17;
    for(int i=first;i<argc;i++) { if(argv[i][0]=='r') r=(unsigned)atoi(argv[i]+1); if(argv[i][0]=='c') c=atoi(argv[i]+1); }
    if(r<200 || r>1000) r=576;
    rate_set(r,c,25.2f);
}
static double wrap200(double f) { f=fmod(f+100.0,200.0); if(f<0) f+=200.0; return f-100.0; }
/* The offset reads tower minus B's LO (B tuned +50 Hz read 50 Hz
   lower), so a slow crystal (negative ppm) reads positive. */
#define CELL_SIGN (-1.0)
/* `lrb cell <MHz> cal [N] [prior PPM] [gN]`: radio B's crystal against an LTE
   tower (towers hold 0.05 ppm, most are GPS locked). Each capture gives the
   offset modulo 200 Hz to ~1 Hz from the 5 ms PSS repeat; the halves'
   average (or a prior, e.g. from `lrb gps cal`) picks the multiple of 200.
   The tune is raw (no ppm applied), so this is B's own crystal as its
   receiver sees it. B's transmit at key-up sat ~50 Hz (0.055 ppm)
   above what this value predicts at 903 MHz (HackRF referenced to the same
   tower), so `set` may leave FT8/FMTX that far high. */
extern float lrb_gps_ppm[2];
static int cell_cal(uint32_t hz,int argc,char **argv)
{
    int n=12, gain=0; double prior=NAN; bool set=false;
    for(int i=3;i<argc;i++) {
        if(argv[i][0]=='g') gain=atoi(argv[i]+1);
        else if(!strcmp(argv[i],"set")) set=true;
        else if(!strcmp(argv[i],"prior") && i+1<argc) {
            ++i;
            if(!strcmp(argv[i],"gps")) {
                if(lrb_gps_ppm[1]==0.0f) { puts("cell cal: no `lrb gps cal` value for radio B yet"); return 1; }
                prior=lrb_gps_ppm[1];
            } else prior=atof(argv[i]);
        }
        else if(argv[i][0]>='0' && argv[i][0]<='9') n=atoi(argv[i]);
    }
    if(n<3) n=3;
    if(n>40) n=40;
    set_rate(argc,argv,3);
    rate_set((unsigned)(FS/1000.0f+0.5f),fcode,45.0f);   /* as many 5 ms periods as the buffer holds */
    if((!lrb_ready() || lrb_uat_running()) || !ensure_mem()) { puts("cell cal: radio not ready or no memory"); return 1; }
    make_tables();
    const lr2021_iq_rx saved=lrb_dev()->rx;
    double sc=0, ss=0, cs=0, cs2=0; int got=0, pci=-1, tries=0;
    for(int i=0;i<n;i++) {
        tries++;
        if(capture(1,hz,gain)) continue;
        cell_hit h={0};
        if(!analyze(&h) || h.pmr<8.0f || h.bursts<2) { printf("  %2d: no PSS (PMR %.1f)\n",i,h.pmr); continue; }
        const double m=wrap200((double)h.cfo+(double)h.dfine);
        sc+=cos(2.0*M_PI*m/200.0); ss+=sin(2.0*M_PI*m/200.0);
        cs+=h.cfo; cs2+=(double)h.cfo*h.cfo; got++; pci=h.pci;
        printf("  %2d: halves %+5.0f Hz, 5 ms phase %+7.2f Hz mod 200, PMR %.1f, %d bursts\n",i,h.cfo,m,h.pmr,h.bursts);
    }
    lrb_configure(&saved);
    if(got<3) { printf("cell cal: %d good captures of %d - no usable LTE carrier at %.1f MHz?\n",got,tries,hz/1e6); return 1; }
    const double M=atan2(ss,sc)*200.0/(2.0*M_PI);
    double R=sqrt(sc*sc+ss*ss)/got; if(R<1e-9) R=1e-9; if(R>1) R=1;
    const double sd=200.0/(2.0*M_PI)*sqrt(-2.0*log(R));
    const double C=cs/got, Csd=sqrt(fmax(cs2/got-C*C,0.0)), Cse=Csd/sqrt((double)got);
    const bool have_prior=!isnan(prior);
    const double ref=have_prior ? CELL_SIGN*prior*1e-6*hz : C;
    const double f=M+200.0*round((ref-M)/200.0);
    printf("cell cal %.1f MHz, PCI %d, %d captures: 5 ms phase %+.2f Hz (sd %.2f) mod 200; halves %+.0f Hz (sd %.0f, mean +-%.0f)\n",
           hz/1e6,pci,got,M,sd,C,Csd,Cse);
    const double ppm=CELL_SIGN*f/hz*1e6;
    printf("  offset %+.2f Hz -> radio B crystal %+.4f ppm (%+.1f Hz at 915 MHz); 200 Hz step chosen by the %s, %.0f Hz away\n",
           f,ppm,ppm*915.0,have_prior?"prior":"halves",fabs(f-ref));
    const bool loose=!have_prior && Cse>35.0, shaky=sd>15.0;
    if(loose) puts("  the halves are too loose to pick the 200 Hz step safely: add captures or 'prior gps' / 'prior <ppm>'");
    if(shaky) puts("  the 5 ms phase disagrees between captures: weak or moving signal, treat as unreliable");
    if(set) {
        if(loose || shaky) puts("  not set: result not reliable");
        else { lrb_gps_ppm[1]=(float)ppm; printf("  set: radio B's crystal is now %+.4f ppm for lrb ft8 (its transmit adds +0.044; until reboot or the next gps cal)\n",ppm); }
    }
    return 0;
}
int lrb_cell_command(int argc,char **argv)
{
    if(argc<2) { puts("usage: lrb cell <MHz> [gN 0=AGC..13] [rKSPS 576] [cCODE 17]\n       lrb cell <MHz> cal [N captures 3..40, default 12] [prior PPM] [gN]  radio B's crystal from an LTE tower"); return 1; }
    int radio=1, gain=0;
    const uint32_t hz=(uint32_t)(atof(argv[1])*1e6+0.5);
    if(argc>=3 && !strcmp(argv[2],"cal")) return cell_cal(hz,argc,argv);
    for(int i=2;i<argc;i++) { if(argv[i][0]=='g') gain=atoi(argv[i]+1); }
    set_rate(argc,argv,2);
    if((!lrb_ready() || lrb_uat_running()) || !ensure_mem()) { puts("cell: radio not ready or no memory"); return 1; }
    const lr2021_iq_rx saved=lrb_dev()->rx;
    const int64_t t0=esp_timer_get_time();
    int e=capture(radio,hz,gain);
    if(e) { printf("cell: capture failed %d (bytes %u of %u)\n",e,(unsigned)raw_bytes,(unsigned)raw_cap); lrb_configure(&saved); return 1; }
    const int64_t t1=esp_timer_get_time();
    cell_hit h={0};
    make_tables();
    analyze(&h);
    const int64_t t2=esp_timer_get_time();
    print_hit(hz,&h,(unsigned)((t2-t0)/1000));
    printf("cell: capture %u ms, analyze %u ms\n",(unsigned)((t1-t0)/1000),(unsigned)((t2-t1)/1000));
    lrb_configure(&saved);
    return 0;
}
int lrb_cellscan_command(int argc,char **argv)
{
    if(argc<3) { puts("usage: lrb cellscan <from MHz> <to MHz> [step kHz, default 100] [gN] [rKSPS] [cCODE] [pPMR, default 8]"); return 1; }
    const uint32_t from=(uint32_t)(atof(argv[1])*1e6+0.5), to=(uint32_t)(atof(argv[2])*1e6+0.5);
    uint32_t step=100000; int radio=1, gain=0; float thr=8;
    for(int i=3;i<argc;i++) {
        if(argv[i][0]=='g') gain=atoi(argv[i]+1); else if(argv[i][0]=='p') thr=(float)atof(argv[i]+1);
        else if(argv[i][0]!='r' && argv[i][0]!='c') step=(uint32_t)atoi(argv[i])*1000u;
    }
    if(to<from || !step || (to-from)/step>2000) { puts("cellscan: at most 2000 steps"); return 1; }
    set_rate(argc,argv,3);
    if((!lrb_ready() || lrb_uat_running()) || !ensure_mem()) { puts("cellscan: radio not ready or no memory"); return 1; }
    const lr2021_iq_rx saved=lrb_dev()->rx;
    unsigned hits=0, fails=0;
    for(uint32_t hz=from;hz<=to;hz+=step) {
        const int64_t t0=esp_timer_get_time();
        if(capture(radio,hz,gain)) { fails++; continue; }
        cell_hit h={0};
        analyze(&h);
        if(h.pmr>=thr) { hits++; print_hit(hz,&h,(unsigned)((esp_timer_get_time()-t0)/1000)); }
    }
    printf("cellscan: %.1f..%.1f MHz done, %u hits, %u capture failures\n",from/1e6,to/1e6,hits,fails);
    lrb_configure(&saved);
    return 0;
}

