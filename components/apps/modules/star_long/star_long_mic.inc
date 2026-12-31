/* SPDX-License-Identifier: GPL-3.0-only
 * The microphone before the coder: rumble off, steady noise down, level even.
   Codec 2 was trained on clean speech. A fan or a hum it codes as voice. */
#define MIC_OVER 1.5f                   /* the minimum of a noise lies below its mean */
#define MIC_LEAST .08f                  /* this much is left of anything */
#define MIC_KEEP .85f
#define MIC_LOOK 94                     /* frames of 16 ms over which a minimum is sought */
enum { MIC_HOP=SLV_MIC_FFT/2, MIC_TOP=12000, MIC_MOST=30, MIC_STEP=64 };
bool slv_mic_open(slv_mic_t *m) {
    memset(m,0,sizeof *m);
    m->fwd=codec2_fftr_alloc(SLV_MIC_FFT,0,NULL,NULL);m->inv=codec2_fftr_alloc(SLV_MIC_FFT,1,NULL,NULL);
    for(int i=0;i<SLV_MIC_FFT;i++) m->win[i]=sinf((float)M_PI*i/SLV_MIC_FFT);
    return m->fwd && m->inv;
}
void slv_mic_close(slv_mic_t *m) {
    if(m->fwd) codec2_fftr_free(m->fwd);
    if(m->inv) codec2_fftr_free(m->inv);
    m->fwd=m->inv=NULL;
}
void slv_mic_start(slv_mic_t *m) {
    memset(m->low,0,sizeof m->low);memset(m->in,0,sizeof m->in);memset(m->out,0,sizeof m->out);
    m->frames=m->at=0;m->gain=m->next=4;m->peak=0;m->voice=false;
}
static float mic_low(slv_mic_t *m,float v) {            /* Butterworth, 120 Hz, 24 dB an octave */
    static const float c[2][2]={{-1.83185386f,.840019937f},{-1.92190889f,.930476416f}};
    for(int k=0;k<2;k++) {
        float *z=m->low[k];const float g=k?1:.884092043f,x=v*g;
        v=x+z[0];z[0]=-2*x-c[k][0]*v+z[1];z[1]=x-c[k][1]*v;
    }
    return v;
}
static void mic_clean(slv_mic_t *m) {
    float *t=m->t;COMP *f=(COMP *)m->f;
    for(int i=0;i<SLV_MIC_FFT;i++) t[i]=m->win[i]*m->in[i];
    codec2_fftr(m->fwd,t,f);
    float heard=0,room=0;
    const bool turn=m->frames && m->frames%MIC_LOOK==0;
    for(int k=0;k<=MIC_HOP;k++) {
        const float p=f[k].real*f[k].real+f[k].imag*f[k].imag;
        if(!m->frames) {m->smooth[k]=m->least[k]=m->noise[k]=p;m->was[k]=0;}
        m->smooth[k]+=.2f*(p-m->smooth[k]);
        if(m->smooth[k]<m->least[k]) m->least[k]=m->smooth[k];
        if(turn) {m->noise[k]=m->least[k];m->least[k]=m->smooth[k];}
        if(m->smooth[k]<m->noise[k]) m->noise[k]=m->smooth[k];
        const float n=MIC_OVER*m->noise[k]+1,over=p/n-1;
        const float s=MIC_KEEP*m->was[k]+(1-MIC_KEEP)*(over>0?over:0);
        float g=s/(1+s);if(g<MIC_LEAST) g=MIC_LEAST;
        if(k>=8 && k<96) {heard+=p;room+=n;}
        m->was[k]=g*g*p/n;f[k].real*=g;f[k].imag*=g;
    }
    m->voice=heard>4*room;                              /* 250 Hz to 3 kHz */
    m->frames++;
    codec2_fftri(m->inv,f,t);
    for(int i=0;i<SLV_MIC_FFT;i++) m->out[i]+=t[i]*m->win[i]/SLV_MIC_FFT;
}
static float mic_even(slv_mic_t *m,const float *x) {    /* fast down, slow up, still in a pause */
    float top=1;
    for(int i=0;i<MIC_STEP;i++) {const float a=fabsf(x[i]);if(a>top)top=a;}
    m->peak=top>m->peak*.9976f?top:m->peak*.9976f;
    float want=MIC_TOP/m->peak;want=want>MIC_MOST?MIC_MOST:want<.5f?.5f:want;
    if(want<m->gain) return m->gain+.5f*(want-m->gain);
    return m->voice?m->gain+.03f*(want-m->gain):m->gain;
}
void slv_mic_run(slv_mic_t *m,int16_t *pcm,int n) {
    for(int i=0;i<n;i++) {
        const float y=m->out[m->at]*(m->gain+(m->next-m->gain)*(m->at%MIC_STEP)/MIC_STEP);
        m->in[MIC_HOP+m->at]=mic_low(m,pcm[i]);
        pcm[i]=(int16_t)(y>32767?32767:y<-32767?-32767:y);
        if(++m->at%MIC_STEP==0) {
            m->gain=m->next;
            if(m->at==MIC_HOP) {
                memmove(m->out,m->out+MIC_HOP,MIC_HOP*sizeof *m->out);memset(m->out+MIC_HOP,0,MIC_HOP*sizeof *m->out);
                mic_clean(m);
                memmove(m->in,m->in+MIC_HOP,MIC_HOP*sizeof *m->in);m->at=0;
            }
            m->next=mic_even(m,m->out+m->at);
        }
    }
}
