#include "cell_core.h"
#include "cell_report.h"
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
/* No row may move: a saved baseline names its window by index, in its file
 * name (_b<index>_) and in its band field, and so do visits, LoRa reports and
 * apps. New rows go to the end. */
const cell_band_t cell_bands[] = {
    {"850 DL / B5",869000000,894000000,5,2400},
    {"900 DL / B8",925000000,960000000,8,3450},
    {"700 DL / B12",729000000,746000000,12,5010},
    {"700 DL / B13",746000000,756000000,13,5180},
    /* Europe's 800 band. In the Americas 791-803 is B28 downlink and 806-821
     * is handset uplink, so this window is not a downlink there. */
    {"800 DL / B20 EU",791000000,821000000,20,6150},
    {"700 DL / B14",758000000,768000000,14,5280},
    {"700 DL / B17",734000000,746000000,17,5730},
    {"850 DL / B26",859000000,894000000,26,8690},
    {"600 DL / B71",617000000,652000000,71,68586},
    /* APT 700 (Argentina, Brazil, Chile and others): downlink 758-803 MHz,
     * EARFCN 9210 at 758.0. 45 MHz is more than a baseline holds, so two
     * windows that share one 5 MHz block, 778-783: the LTE search keeps
     * 700 kHz off each window's edges, and the overlap leaves every raster
     * centre from 758.7 to 802.3 inside one of them. Argentina's three
     * carriers (758-768, 768-778, 778-793) are each whole in one window. */
    {"700 DL / B28 lo",758000000,783000000,28,9210},
    {"700 DL / B28 hi",778000000,803000000,28,9410},
    /* Above the RTL-SDR tuner: HackRF, or an LR2021. */
    {"1900 DL / B2",1930000000,1990000000,2,600},
    {"AWS DL / B4",2110000000,2155000000,4,1950},
    {"1900 DL / B25",1930000000,1995000000,25,8040},
    {"AWS DL / B66",2110000000,2200000000,66,66436},
    /* From here on in the order they were added. */
    {"2100 DL / B1",2110000000,2170000000,1,0},
    {"1800 DL / B3",1805000000,1880000000,3,1200},
    {"2600 DL / B7",2620000000,2690000000,7,2750},
    {"2300 DL / B30",2350000000,2360000000,30,9770},
    {"2600 TD / B38",2570000000,2620000000,38,37750},
    {"2300 TD / B40",2300000000,2400000000,40,38650},
    {"2500 TD / B41",2496000000,2690000000,41,39650},
    {"3500 TD / B48",3550000000u,3700000000u,48,55240},     /* CBRS */
    {"700 DL / B29",717000000,728000000,29,9660},           /* downlink only, beside another band */
    {"AWS DL / B70",1995000000,2020000000,70,68336},
    {"2000 TD / B34",2010000000,2025000000,34,36200},
    {"1900 TD / B39",1880000000,1920000000,39,38250},
    {"3500 TD / B42",3400000000u,3600000000u,42,41590},
};
enum { B5, B8, B12, B13, B20, B14, B17, B26, B71, B28L, B28H, B2, B4, B25, B66,
       B1, B3, B7, B30, B38, B40, B41, B48, B29, B70, B34, B39, B42, ROWS };
_Static_assert(ROWS==sizeof(cell_bands)/sizeof(cell_bands[0]),"a name for every row");
const unsigned cell_band_total = sizeof(cell_bands)/sizeof(cell_bands[0]);
/* A report names its band by row; CW1 must hold every row. */
_Static_assert(sizeof(cell_bands)/sizeof(cell_bands[0]) <= CELL_REPORT_BAND_ROWS, "CW1 band rows");
/* B12/B17, B13, B5, B25 twice and B4/B66 for the US; then 763.0 (B14, and
 * Movistar's B28 in Argentina), 773.0 (Personal) and 785.5 (Claro's 15 MHz)
 * as assigned in Argentina's 2015 700 MHz award. 881.5 is B5's centre in
 * both countries. */
const uint32_t cell_hrf_centers[CELL_HRF_CHANNELS]={
    739000000,751000000,881500000,1981250000,1992500000,2150000000,
    763000000,773000000,785500000};
const int16_t cell_gains[CELL_GAINS]={77,144,197,254,297,372};
bool cell_gain_valid(int tenths)
{
    for(unsigned i=0;i<CELL_GAINS;i++) if(cell_gains[i]==tenths) return true;
    return false;
}
bool cell_overloaded(uint32_t rails,uint32_t samples)
{
    return samples && (uint64_t)rails*1000u>(uint64_t)samples*CELL_RAIL_PER_MILLE;
}
unsigned cell_row_reach(unsigned row)
{
    if(row>=cell_band_total)return 0;
    const cell_band_t *b=&cell_bands[row];
    /* The R820T stops at 1766 MHz, and a survey pass holds 35 MHz; the LR2021
     * locks up to about 2740 MHz. */
    return CELL_REACH_HACKRF|(b->high<=2690000000u?CELL_REACH_LR:0)|
        (b->high<=1766000000u && b->high-b->low<=CELL_MAX_BINS*CELL_BIN?CELL_REACH_RTL:0);
}

/* The bands in use by country: operators' LTE networks as listed per region.
 * Of two that hold one frequency the first gives the name, so the narrower
 * comes first (5 before 26, 2 before 25, 4 before 66). */
static const uint8_t US[]={B12,B13,B5,B26,B14,B17,B71,B29,B2,B4,B25,B66,B30,B70,B41,B48};
static const uint8_t CANADA[]={B12,B13,B5,B26,B17,B71,B29,B2,B4,B25,B66,B30,B7,B38,B41,B42};
static const uint8_t LATIN[]={B28L,B28H,B5,B8,B2,B4,B66,B3,B1,B7,B38};
static const uint8_t EUROPE[]={B20,B8,B28L,B28H,B3,B1,B7,B38,B40,B42};
static const uint8_t ASIA[]={B28L,B28H,B5,B8,B3,B1,B40,B7,B38,B41,B42};
static const uint8_t JAPAN[]={B8,B26,B28L,B28H,B3,B1,B41,B42};
static const uint8_t CHINA[]={B5,B8,B3,B1,B34,B39,B40,B41};
static const uint8_t ALL[]={B5,B8,B12,B13,B20,B14,B17,B26,B71,B28L,B28H,B2,B4,B25,B66,
    B1,B3,B7,B30,B38,B40,B41,B48,B29,B70,B34,B39,B42};
_Static_assert(sizeof(ALL)==ROWS,"ALL is all of them");
#define PROFILE(a) a,sizeof(a)
static const struct { const char *name,*where; const uint8_t *row; uint8_t n; } REGION[CELL_REGIONS]={
    [CELL_REGION_AUTO]={"AUTO","from the cells and the GPS",PROFILE(ALL)},
    [CELL_REGION_US]={"US","United States",PROFILE(US)},
    [CELL_REGION_CANADA]={"CANADA","Canada",PROFILE(CANADA)},
    [CELL_REGION_LATIN]={"LATIN AM.","Mexico, Caribbean, South America",PROFILE(LATIN)},
    [CELL_REGION_EUROPE]={"EUROPE","Europe, Africa, Middle East",PROFILE(EUROPE)},
    [CELL_REGION_ASIA]={"ASIA PAC.","Asia, Australia, New Zealand",PROFILE(ASIA)},
    [CELL_REGION_JAPAN]={"JAPAN","Japan",PROFILE(JAPAN)},
    [CELL_REGION_CHINA]={"CHINA","China",PROFILE(CHINA)},
    [CELL_REGION_ALL]={"ALL","every band known here",PROFILE(ALL)},
};
static volatile uint8_t region_now=CELL_REGION_ALL;
static unsigned profile(unsigned r){return r==CELL_REGION_AUTO || r>=CELL_REGIONS?CELL_REGION_ALL:r;}
const char *cell_region_name(unsigned r){return r<CELL_REGIONS?REGION[r].name:"?";}
const char *cell_region_where(unsigned r){return r<CELL_REGIONS?REGION[r].where:"";}
void cell_region_use(unsigned r){region_now=(uint8_t)profile(r);}
unsigned cell_region(void){return region_now;}
uint32_t cell_rows_mask(const uint8_t *row,unsigned n)
{
    uint32_t m=0;
    for(unsigned i=0;i<n;i++)m|=1u<<row[i];
    return m;
}
uint32_t cell_region_rows(unsigned r){r=profile(r);return cell_rows_mask(REGION[r].row,REGION[r].n);}
unsigned cell_region_walk(unsigned r,unsigned reach,uint8_t *out)
{
    unsigned n=0;
    r=profile(r);
    for(unsigned i=0;i<REGION[r].n;i++) {
        const unsigned a=REGION[r].row[i];
        if(!(cell_row_reach(a)&reach))continue;
        bool inside=false;
        for(unsigned k=0;k<REGION[r].n;k++) {
            const unsigned b=REGION[r].row[k];
            if(b!=a && (cell_row_reach(b)&reach) && cell_bands[b].low<=cell_bands[a].low && cell_bands[b].high>=cell_bands[a].high)inside=true;
        }
        if(!inside)out[n++]=(uint8_t)a;
    }
    return n;
}
unsigned cell_region_for_mcc(unsigned mcc)
{
    if((mcc>=310 && mcc<=316) || mcc==330 || mcc==332)return CELL_REGION_US;      /* and Puerto Rico, the Virgin Islands */
    if(mcc==302)return CELL_REGION_CANADA;
    if(mcc==440 || mcc==441)return CELL_REGION_JAPAN;
    if(mcc==460 || mcc==461)return CELL_REGION_CHINA;
    if((mcc>=334 && mcc<=376) || (mcc>=700 && mcc<=759))return CELL_REGION_LATIN;
    if((mcc>=202 && mcc<=297) || (mcc>=415 && mcc<=438) || (mcc>=602 && mcc<=659))return CELL_REGION_EUROPE;
    if((mcc>=400 && mcc<=472) || (mcc>=502 && mcc<=555))return CELL_REGION_ASIA;
    return CELL_REGION_AUTO;                                /* 001 and 999 are no country */
}
unsigned cell_region_for_place(const char *p)
{
    static const struct { char in[3]; uint8_t region; } code[]={
        {"US",CELL_REGION_US},{"PR",CELL_REGION_US},{"CA",CELL_REGION_CANADA},{"JP",CELL_REGION_JAPAN},{"CN",CELL_REGION_CHINA},
        {"MX",CELL_REGION_LATIN},{"AR",CELL_REGION_LATIN},{"BR",CELL_REGION_LATIN},{"CL",CELL_REGION_LATIN},{"CO",CELL_REGION_LATIN},{"PE",CELL_REGION_LATIN},
        {"AU",CELL_REGION_ASIA},{"NZ",CELL_REGION_ASIA},{"KR",CELL_REGION_ASIA},{"IN",CELL_REGION_ASIA},{"ID",CELL_REGION_ASIA},{"PH",CELL_REGION_ASIA},{"TH",CELL_REGION_ASIA}};
    static const char europe[]="GB IE FR ES PT DE IT NL BE CH AT PL CZ SE NO FI DK UA RO GR TR RU ZA IL SA AE EG ";
    if(!p || !p[0] || !p[1] || (p[2] && p[2]!='-'))return CELL_REGION_AUTO;
    for(unsigned i=0;i<sizeof(code)/sizeof(code[0]);i++)if(!strncmp(p,code[i].in,2))return code[i].region;
    for(const char *e=europe;*e;e+=3)if(!strncmp(p,e,2))return CELL_REGION_EUROPE;
    return CELL_REGION_AUTO;
}

bool cell_earfcn_to_hz(unsigned band,unsigned earfcn,uint32_t *hz)
{
    if(band>=cell_band_total || earfcn<cell_bands[band].offs ||
       earfcn-cell_bands[band].offs>=(cell_bands[band].high-cell_bands[band].low)/CELL_RASTER_HZ) return false;
    const uint32_t f=cell_bands[band].low+(uint32_t)(earfcn-cell_bands[band].offs)*CELL_RASTER_HZ;
    if(hz)*hz=f;
    return true;
}
bool cell_hz_to_earfcn(unsigned band,uint32_t hz,unsigned *earfcn)
{
    if(band>=cell_band_total || hz<cell_bands[band].low || hz>=cell_bands[band].high ||
       (hz-cell_bands[band].low)%CELL_RASTER_HZ) return false;
    if(earfcn)*earfcn=cell_bands[band].offs+(hz-cell_bands[band].low)/CELL_RASTER_HZ;
    return true;
}
void cell_band_earfcns(unsigned band,unsigned *first,unsigned *last)
{
    if(band>=cell_band_total){if(first)*first=0;if(last)*last=0;return;}
    if(first)*first=cell_bands[band].offs;
    if(last)*last=cell_bands[band].offs+(cell_bands[band].high-cell_bands[band].low)/CELL_RASTER_HZ-1;
}
static bool holds(unsigned i,uint32_t hz){return i<cell_band_total && hz>=cell_bands[i].low && hz<cell_bands[i].high;}
int cell_band_row(unsigned band,uint32_t hz)
{
    for(unsigned i=0;i<cell_band_total;i++)if(cell_bands[i].band==band && holds(i,hz))return (int)i;
    return -1;
}
unsigned cell_bands_at(uint32_t hz,int selected,unsigned *out,unsigned max)
{
    unsigned n=0;
    if(!out || !max) return 0;
    if(selected>=0 && holds((unsigned)selected,hz)) out[n++]=(unsigned)selected;
    const unsigned region=region_now;
    for(int pass=0;pass<2;pass++) {
        const uint8_t *row=pass?ALL:REGION[region].row;
        for(unsigned at=0;at<(pass?ROWS:REGION[region].n) && n<max;at++) {
            const unsigned i=row[at];
            if(!holds(i,hz)) continue;
            bool seen=false;
            for(unsigned k=0;k<n;k++) if(cell_bands[out[k]].band==cell_bands[i].band) seen=true;
            if(!seen) out[n++]=i;
        }
        if(n)break;
    }
    return n;
}
uint32_t cell_rows_at(uint32_t hz)
{
    uint32_t m=0;
    for(unsigned i=0;i<cell_band_total;i++)if(holds(i,hz))m|=1u<<i;
    return m;
}
int cell_band_for_hz(uint32_t hz)
{
    unsigned b;
    return cell_bands_at(hz,-1,&b,1)?(int)b:-1;
}
bool cell_band_label(uint32_t hz,int selected,char *out,size_t n)
{
    unsigned b[2],e[2];
    /* The window being surveyed says which band this is; without one, both
     * readings of an overlap are shown rather than a guess at the region. */
    unsigned k=cell_bands_at(hz,selected,b,selected>=0 && holds((unsigned)selected,hz)?1:2);
    if(!k) {if(n)*out=0;return false;}
    bool raster=true;
    for(unsigned i=0;i<k;i++) raster=cell_hz_to_earfcn(b[i],hz,&e[i]) && raster;
    if(k==1 && raster) snprintf(out,n,"B%u / EARFCN %u",cell_bands[b[0]].band,e[0]);
    else if(k==1) snprintf(out,n,"B%u",cell_bands[b[0]].band);
    /* As wide as one band's label, which is what the HIGH RATE picker fits. */
    else if(raster) snprintf(out,n,"B%u %u/B%u %u",cell_bands[b[0]].band,e[0],cell_bands[b[1]].band,e[1]);
    else snprintf(out,n,"B%u/B%u",cell_bands[b[0]].band,cell_bands[b[1]].band);
    return true;
}
bool cell_gps_valid(bool fix,int64_t timestamp,int64_t now,double lat,double lon,float hdop)
{
    return fix && timestamp>0 && now>=timestamp && now-timestamp<5000000 &&
        isfinite(lat) && isfinite(lon) && fabs(lat)<=90 && fabs(lon)<=180 &&
        isfinite(hdop) && hdop>0 && hdop<=5;
}
bool cell_coverage_complete(unsigned planned,unsigned attempted,unsigned usable,unsigned discarded)
{
    return planned && attempted==planned && usable==planned && !discarded;
}
uint32_t cell_checksum(const cell_baseline_t *b)
{
    const uint8_t *p=(const uint8_t *)b;
    uint32_t h=2166136261u;
    for(unsigned i=0;i<offsetof(cell_baseline_t,checksum);i++) h=(h^p[i])*16777619u;
    return h;
}
bool cell_baseline_valid(const cell_baseline_t *b,unsigned band,int gain,int lat,int lon,bool located,bool antenna)
{
    if(!cell_row_rtl(band) || b->magic!=0x43454c4c || b->version!=CELL_BASELINE_VERSION ||
       b->receiver!=CELL_RECEIVER_RTL || b->calibration!=CELL_CALIBRATION ||
       b->band!=band || b->rate!=CELL_RATE || gain<=0 || b->gain!=(uint32_t)gain || b->passes!=3 ||
       b->count!=(cell_bands[band].high-cell_bands[band].low)/CELL_BIN ||
       b->count>CELL_MAX_BINS || b->located!=located || b->antenna!=antenna ||
       b->lat_tile!=lat || b->lon_tile!=lon || b->checksum!=cell_checksum(b)) return false;
    for(unsigned i=0;i<b->count;i++) if(b->power[i]==CELL_MISSING) return false;
    return true;
}
unsigned cell_compare(const int8_t *base,const int8_t *now,uint8_t *streak,unsigned n,bool comparable)
{
    unsigned changed=0;
    for(unsigned i=0;i<n;i++) {
        bool rise=comparable && base[i]!=CELL_MISSING && now[i]!=CELL_MISSING &&
                  now[i]>=-65 && (int)now[i]-(int)base[i]>=12;
        if(!rise) streak[i]=0;
        else if(streak[i]<3) streak[i]++;
        if(streak[i]>=3) changed++;
    }
    return changed;
}
bool cell_motion_quiet(float ax,float ay,float az,float gx,float gy,float gz)
{
    float a=ax*ax+ay*ay+az*az, g=gx*gx+gy*gy+gz*gz;
    return isfinite(a) && isfinite(g) && a>.85f && a<1.15f && g<25.f;
}
void cell_motion_reset(cell_motion_t *m)
{
    m->seeded=false;
}
bool cell_motion_step(cell_motion_t *m,float ax,float ay,float az,float gx,float gy,float gz)
{
    const float g[3]={gx,gy,gz};
    float a=ax*ax+ay*ay+az*az, raw=gx*gx+gy*gy+gz*gz;
    if(!isfinite(a) || !isfinite(raw)) return false;
    if(!m->seeded) {for(int i=0;i<3;i++) m->rest[i]=g[i]; m->seeded=true;}
    float d=0;
    for(int i=0;i<3;i++) {float e=g[i]-m->rest[i]; d+=e*e; m->rest[i]+=e*.05f;}
    /* 5 deg/s off the resting reading, and never more than 60 deg/s in all. */
    return a>.85f && a<1.15f && d<25.f && raw<3600.f;
}

void cell_ppm_reset(cell_ppm_t *p){memset(p,0,sizeof(*p));}
bool cell_ppm_add(cell_ppm_t *p,uint32_t hz,int pci,int cfo,float applied)
{
    if(!p || !hz) return false;
    float v=applied-(float)cfo*1e6f/(float)hz;
    if(!isfinite(v) || fabsf(v)>150.f) return false;
    unsigned i=0;
    for(;i<p->n;i++) if(p->hz[i]==hz && p->pci[i]==pci) break;
    if(i==p->n) {
        if(p->n<CELL_PPM_MAX) p->n++;
        else {i=p->next;p->next=(p->next+1)%CELL_PPM_MAX;}
    }
    p->hz[i]=hz;p->pci[i]=(int16_t)pci;p->ppm[i]=v;
    return true;
}
bool cell_ppm_estimate(const cell_ppm_t *p,cell_ppm_est_t *out)
{
    if(!p || !out || !p->n) return false;
    float v[CELL_PPM_MAX];
    for(unsigned i=0;i<p->n;i++){float x=p->ppm[i];unsigned j=i;while(j && v[j-1]>x){v[j]=v[j-1];j--;}v[j]=x;}
    float med=p->n&1?v[p->n/2]:(v[p->n/2-1]+v[p->n/2])*.5f;
    float lo=1e9f,hi=-1e9f;unsigned agree=0;
    for(unsigned i=0;i<p->n;i++) if(fabsf(v[i]-med)<=CELL_PPM_AGREE) {
        agree++;if(v[i]<lo)lo=v[i];if(v[i]>hi)hi=v[i];
    }
    *out=(cell_ppm_est_t){med,agree?hi-lo:0,p->n,agree};
    return true;
}
void cell_cfo_window(unsigned agree,float est,float applied,uint32_t hz,int *centre,int *span)
{
    int c=0,s=40000;
    if(agree>1 && hz) {
        /* Cells that agree leave one place to look, a third of the work. */
        float expect=-(est-applied)*(float)hz/1e6f;
        c=(int)lroundf(fminf(fmaxf(expect,-40000),40000));s=0;
    } else if(agree && hz) {
        float expect=-(est-applied)*(float)hz/1e6f;
        c=(int)lroundf(expect/CELL_CFO_STEP)*CELL_CFO_STEP;
        if(c>35000)c=35000;
        if(c<-35000)c=-35000;
        s=CELL_CFO_STEP;
    }
    if(centre)*centre=c;
    if(span)*span=s;
}

/* The 25 kHz bin at i, smoothed over five bins (125 kHz) so one noisy bin is
 * not a carrier edge. Missing bins do not count. */
static int smooth(const int8_t *db,unsigned n,unsigned i)
{
    int sum=0,count=0;
    for(int d=-2;d<=2;d++) {
        int k=(int)i+d;
        if(k<0 || k>=(int)n || db[k]==CELL_MISSING) continue;
        sum+=db[k];count++;
    }
    return count?(sum-(sum<0?count/2:-count/2))/count:CELL_MISSING;
}
int cell_floor(const int8_t *db,unsigned n)
{
    if(!db || n<8) return CELL_MISSING;
    /* The floor is the fifth percentile of the pass, not its minimum or its
     * median: a band that is one 10 MHz carrier is still 10% guard band. */
    uint16_t hist[129]={0};unsigned valid=0;
    for(unsigned i=0;i<n;i++) {
        int v=smooth(db,n,i);if(v==CELL_MISSING)continue;
        if(v>0)v=0;
        if(v<-128)v=-128;
        hist[-v]++;valid++;
    }
    if(valid<8) return CELL_MISSING;
    unsigned target=valid/20,seen=0;int fl=0;
    for(int k=128;k>=0;k--) {seen+=hist[k];if(seen>target){fl=-k;break;}}
    return fl;
}
unsigned cell_plateaus(const int8_t *db,unsigned n,uint32_t start,uint32_t bin,
                       cell_plateau_t *out,unsigned max,int *floor_db)
{
    if(floor_db)*floor_db=CELL_MISSING;
    if(!db || !out || !max || !bin || n<8) return 0;
    int fl=cell_floor(db,n);
    if(fl==CELL_MISSING) return 0;
    if(floor_db)*floor_db=fl;
    const int thr=fl+CELL_GATE_DB,min_level=fl+CELL_GATE_DB+3;
    const uint32_t min_width=800000;
    unsigned count=0;
    for(unsigned i=0;i<n;) {
        if(smooth(db,n,i)<thr){i++;continue;}
        unsigned first=i,last=i,gap=0;
        for(i++;i<n;i++) {
            if(smooth(db,n,i)>=thr){last=i;gap=0;}
            else if(++gap>3)break;
        }
        unsigned w=last-first+1;
        if((uint32_t)w*bin<min_width) continue;
        long sum=0;unsigned c=0;
        for(unsigned k=first+w/4;k<=last-w/4;k++){sum+=smooth(db,n,k);c++;}
        int level=c?(int)(sum/(long)c):thr;
        if(level<min_level) continue;
        unsigned lo=first,hi=last;
        for(unsigned k=first;k<=last;k++) if(smooth(db,n,k)>=level-4){lo=k;break;}
        for(unsigned k=last+1;k-->first;) if(smooth(db,n,k)>=level-4){hi=k;break;}
        cell_plateau_t pl={start+(uint32_t)lo*bin,start+(uint32_t)(hi+1)*bin,(int8_t)level};
        if(pl.hi-pl.lo<min_width) continue;
        /* Smoothing and the -4 dB edge sit about 40 kHz inside a carrier's own
         * edge on each side; put them back. */
        pl.lo=pl.lo>start+40000?pl.lo-40000:start;
        pl.hi+=40000;
        unsigned slot=count;
        if(count<max) count++;
        else {
            slot=0;
            for(unsigned k=1;k<max;k++) if(out[k].level<out[slot].level) slot=k;
            if(out[slot].level>=pl.level) continue;
        }
        out[slot]=pl;
    }
    for(unsigned a=1;a<count;a++) {cell_plateau_t t=out[a];unsigned b=a;while(b && out[b-1].lo>t.lo){out[b]=out[b-1];b--;}out[b]=t;}
    return count;
}
void cell_bins_from_levels(const float *dbm,unsigned n,uint32_t low,uint32_t high,
                           int8_t *out,unsigned bins,uint32_t bin_hz)
{
    if(!out)return;
    for(unsigned i=0;i<bins;i++) {
        out[i]=CELL_MISSING;
        if(!dbm || n<2 || high<=low)continue;
        const float at=((float)i+.5f)*(float)bin_hz*(float)(n-1)/(float)(high-low);
        unsigned k=(unsigned)at;if(k>n-2)k=n-2;
        float v[2];
        /* One reading of a carrier's noise-like signal scatters by a few dB:
         * its neighbours steady it and leave the carrier's middle where it is. */
        for(unsigned j=0;j<2;j++) {
            const unsigned c=k+j,a=c?c-1:c,b=c+1<n?c+1:c;
            v[j]=(dbm[a]+2*dbm[c]+dbm[b])/4;
        }
        float x=at-(float)k;if(x>1)x=1;
        const int db=(int)lroundf(v[0]+(v[1]-v[0])*x);
        out[i]=(int8_t)(db<-127?-127:db>0?0:db);
    }
}
unsigned cell_columns(const int8_t *db,unsigned n,uint32_t start,uint32_t bin,
                      int8_t *col,uint8_t *mark,unsigned ncol,
                      cell_plateau_t *pl,unsigned max,int *floor_db)
{
    if(floor_db)*floor_db=CELL_MISSING;
    if(!col || !mark || !ncol) return 0;
    memset(col,CELL_MISSING,ncol);memset(mark,0,ncol);
    if(!db || !n) return 0;
    for(unsigned i=0;i<n;i++) {
        unsigned c=(unsigned)((uint64_t)i*ncol/n);
        if(db[i]!=CELL_MISSING && db[i]>col[c]) col[c]=(int8_t)db[i];
    }
    unsigned np=cell_plateaus(db,n,start,bin,pl,max,floor_db);
    const uint64_t span=(uint64_t)n*bin;
    for(unsigned p=0;p<np;p++) {
        /* A plateau's edges are put back 40 kHz outside the bins that held
         * it, so they can fall past the pass on either side. */
        uint64_t lo=pl[p].lo>start?pl[p].lo-start:0,hi=pl[p].hi>start?pl[p].hi-start:0;
        unsigned a=(unsigned)(lo*ncol/span),b=hi?(unsigned)((hi-1)*ncol/span):0;
        if(b>=ncol) b=ncol-1;
        for(unsigned c=a;c<=b;c++) mark[c]|=1;
    }
    return np;
}
static uint32_t raster_snap(uint32_t x,uint32_t first,uint32_t last)
{
    if(x<=first) return first;
    if(x>=last) return last;
    return first+((x-first+CELL_RASTER_HZ/2)/CELL_RASTER_HZ)*CELL_RASTER_HZ;
}
static unsigned add_point(uint32_t *out,unsigned n,unsigned max,uint32_t hz)
{
    for(unsigned i=0;i<n;i++) if(out[i]==hz) return n;
    if(n<max) out[n++]=hz;
    return n;
}
/* The raster point nearest an estimated centre. The true centre is on the
 * raster, so an estimate more than 30 kHz from the nearest point may belong
 * to its neighbour: take that one too. */
static unsigned add_near(uint32_t *out,unsigned n,unsigned max,uint32_t x,uint32_t first,uint32_t last)
{
    uint32_t centre=raster_snap(x,first,last);
    n=add_point(out,n,max,centre);
    int32_t e=(int32_t)x-(int32_t)centre;
    if(e>30000 && centre+CELL_RASTER_HZ<=last) n=add_point(out,n,max,centre+CELL_RASTER_HZ);
    if(e<-30000 && centre>=first+CELL_RASTER_HZ) n=add_point(out,n,max,centre-CELL_RASTER_HZ);
    return n;
}
unsigned cell_candidates(const cell_plateau_t *p,unsigned np,uint32_t first,uint32_t last,
                         uint32_t *out,unsigned max)
{
    static const uint32_t occupied[]={1080000,2700000,4500000,9000000,13500000,18000000};
    static const uint32_t half[]={1350000,2250000,4500000,6750000,9000000};
    if(!p || !np || !out || !max || last<first) return 0;
    unsigned order[CELL_PLATEAU_MAX],n=0;
    if(np>CELL_PLATEAU_MAX) np=CELL_PLATEAU_MAX;
    for(unsigned i=0;i<np;i++) {unsigned j=n++;while(j && p[order[j-1]].level<p[i].level){order[j]=order[j-1];j--;}order[j]=i;}
    unsigned count=0;
    for(unsigned o=0;o<np && count<max;o++) {
        const cell_plateau_t *pl=&p[order[o]];
        uint32_t width=pl->hi-pl->lo,mid=pl->lo+width/2;
        bool fit=false;
        for(unsigned k=0;k<6;k++) {
            uint32_t tol=occupied[k]/16;
            if(tol<250000)tol=250000;
            uint32_t d=width>occupied[k]?width-occupied[k]:occupied[k]-width;
            if(d<=tol) fit=true;
        }
        count=add_near(out,count,max,mid,first,last);
        if(!fit) {
            /* Merged or odd-sized: a carrier's edge sits half its occupied
             * width from its centre. */
            for(unsigned k=0;k<5;k++) {
                if(width+400000<2*half[k]) continue;
                count=add_near(out,count,max,pl->lo+half[k],first,last);
                count=add_near(out,count,max,pl->hi-half[k],first,last);
            }
        }
    }
    for(unsigned a=1;a<count;a++) {uint32_t t=out[a];unsigned b=a;while(b && out[b-1]>t){out[b]=out[b-1];b--;}out[b]=t;}
    return count;
}

unsigned cell_duplex(uint32_t hz)
{
    static const struct { uint16_t low,high; uint8_t kind; } tdd[]={   /* MHz */
        {1880,1920,2},{2010,2020,3},{2020,2025,2},  /* 39; 34, over 70 */
        {2300,2350,2},{2350,2360,3},{2360,2400,2},  /* 40, over 30 */
        {2483,2620,2},{2620,2690,3},                /* 53, 38, 41, over 7 */
        {3400,3800,2}};                             /* 42, 43, 48 */
    for(unsigned i=0;i<sizeof(tdd)/sizeof(tdd[0]);i++)
        if(hz>=tdd[i].low*1000000u && hz<tdd[i].high*1000000u)return tdd[i].kind;
    return 1;
}

unsigned cell_plan_points(unsigned band,uint32_t *out,unsigned n,unsigned max)
{
    /* Licence blocks are 5 MHz (6 in the lower 700), so centres sit on a
     * 2.5 MHz grid within each; the rest are the known exceptions. Europe's
     * 800 band is three blocks of 10. Bands 41 and 42 have no common grid:
     * there the occupancy pass alone says where to look. */
    static const struct { uint32_t first_khz; uint16_t step_khz; uint8_t count; } plan[]={
        {619500,2500,13},{719000,6000,2},{731500,2500,6},{737000,6000,2},{751000,0,1},{763000,0,1},
        {773000,10000,2},{785500,0,1},{796000,10000,3},
        {871500,2500,9},{872500,2500,7},{862900,0,1},
        {1807500,2500,29},{1882500,2500,15},{1932500,2500,25},{1997500,2500,9},{2012500,2500,5},{2112500,2500,35},
        {2302500,2500,39},{2355000,0,1},{2572500,2500,19},{2622500,2500,27},
        {3555000,5000,28}};
    if(band>=cell_band_total || !out)return n;
    const uint32_t low=cell_bands[band].low+700000,high=cell_bands[band].high-700000;
    for(unsigned i=0;i<sizeof(plan)/sizeof(plan[0]);i++)for(unsigned k=0;k<plan[i].count;k++) {
        uint32_t hz=(plan[i].first_khz+plan[i].step_khz*k)*1000u;
        if(hz>=low && hz<=high)n=add_point(out,n,max,hz);
    }
    return n;
}
