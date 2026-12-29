/* LS_TEST_SOURCES: ${APP}/cell/lte_fft.c */
/* LS_TEST_INCLUDE: ${APP}/cell */
/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_test.h"
#include "../../components/lakeshark/apps/cell/nr_ssb.c"
#include <stdlib.h>

static int16_t raw[32760];
static z grid[4][240];
static ssb_work_t work;

// Transmit-side mathematics only. No radio or output file.
static void waveform(unsigned pci,unsigned spacing,unsigned index,bool damage,bool eight,int cfo)
{
    int a[127]={1},b[127]={1},p[127]={0,1,1,0,1,1,1};
    memset(grid,0,sizeof(grid));
    for(int i=0;i<120;i++){
        a[i+7]=a[i]^a[i+4];b[i+7]=b[i]^b[i+1];p[i+7]=p[i]^p[i+4];
    }
    for(int i=0;i<127;i++){
        grid[0][i+56].r=signbit_nr(p[(i+43*(pci%3))%127]);
        grid[2][i+56].r=signbit_nr(a[(i+15*(pci/336)+5*(pci%3))%127]^b[(i+(pci/3)%112)%127]);
    }
    unsigned sfn=726;
    uint8_t bits[56]={0},polar[512]={0};
    for(int i=0;i<10;i++)bits[order[i]]=(sfn>>(9-i))&1;
    bits[order[10]]=index>>2;bits[order[29]]=1;bits[order[15]]=1;
    gold_t g=gold(pci,29*((sfn>>1)&3));
    for(int i=0;i<32;i++)if(i!=0 && i!=6 && i!=24)bits[i]^=next(&g)<0;
    uint32_t crc=0;
    for(int i=0;i<32;i++){
        crc=(crc<<1)^(bits[i]<<24);
        if(crc&0x1000000)crc^=0x1b2b117;
    }
    for(int i=0;i<24;i++)bits[32+i]=(crc>>(23-i))&1;
    bits[55]^=damage;
    for(int i=0;i<56;i++)polar[info[i]]=bits[il[i]];
    for(int stride=1;stride<512;stride*=2)
        for(int j=0;j<512;j++)if(!(j&stride))polar[j]^=polar[j+stride];
    gold_t dm=gold((1+index)*(2048*(1+pci/4)+64)+pci%4,0);
    g=gold(pci,864*(eight?index:index%4));
    int n=0;
    for(int l=1;l<=3;l++)for(int k=0;k<240;k++){
        if(l==2 && k>=48 && k<192)continue;
        if((unsigned)k%4==pci%4){grid[l][k].r=next(&dm);grid[l][k].i=next(&dm);}
        else {
            for(int q=0;q<2;q++,n++){
                int i=n%512;
                float value=signbit_nr(polar[subblock[i/16]*16+i%16])*next(&g);
                if(q)grid[l][k].i=value;else grid[l][k].r=value;
            }
        }
    }
    memset(raw,0,sizeof(raw));
    // Evaluate the OFDM sum at the receiver's actual 16 MHz sampling times.
    for(int j=0;j<16380;j++){
        double at=(j-1731.)*spacing/16000.;
        int l=(int)floor((at+18./256.)/(1+18./256.));
        if(l<0 || l>3)continue;
        z v={0};
        for(int k=0;k<240;k++){
            double phase=(at-l*(1+18./256.))*(k-120)+(double)cfo*j/16000000.;
            sum(&v,times(grid[l][k],unit((float)(6.28318530718*phase))));
        }
        raw[2*j]=(int16_t)(v.r*300);raw[2*j+1]=(int16_t)(v.i*300);
    }
}
LS_CASE(nr_pbch_checks_crc_before_reporting_a_cell)
{
    for(int i=0;i<3;i++){
        nr_ssb_t result;
        unsigned pci=i?1007:342,spacing=i?30:15;
        waveform(pci,spacing,i?7:2,false,i==2,2300);
        LS_CHECK(nr_ssb_read(raw,16380,spacing,&work,&result,NULL,NULL));
        LS_EQ_UINT(result.pci,pci);
        LS_EQ_UINT(result.sfn,726);
        LS_EQ_UINT(result.beam,i==2?7:i?3:2);
        LS_CHECK(result.half==!!i && !result.barred);
        waveform(pci,spacing,i?7:2,true,i==2,2300);
        LS_CHECK(!nr_ssb_read(raw,16380,spacing,&work,&result,NULL,NULL));
    }
}
LS_CASE(nr_15khz_sync_spans_the_c6_clock_error)
{
    for(int cfo=-54000;cfo<=54000;cfo+=108000){
        waveform(342,15,2,false,false,cfo);
        for(unsigned j=0;j<16380;j++){raw[2*j]+=2400;raw[2*j+1]-=1300;}
        nr_ssb_t result;
        LS_CHECK(nr_ssb_read(raw,16380,15,&work,&result,NULL,NULL));
        LS_EQ_UINT(result.pci,342);
        LS_EQ_UINT(result.sfn,726);
        LS_CHECK(abs(result.cfo-cfo)<3000);
    }
}
LS_CASE(nr_short_look_and_silence)
{
    nr_ssb_t result;memset(raw,0,sizeof(raw));
    LS_CHECK(!nr_ssb_read(raw,16380,15,&work,&result,NULL,NULL));
    LS_CHECK(!nr_ssb_read(raw,4096,15,&work,&result,NULL,NULL));
    LS_CHECK(!nr_ssb_read(raw,16380,60,&work,&result,NULL,NULL));
}
