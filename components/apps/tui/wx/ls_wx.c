#include "ls_wx.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

static bool split_utc(time_t t,struct tm *out)
{
#ifdef _WIN32
    return !gmtime_s(out,&t);
#else
    return gmtime_r(&t,out)!=NULL;
#endif
}

static bool fix(double a,double b)
{
    return fabs(a)<=85.05112878 && fabs(b)<=180;
}

static bool recent(int64_t now,int64_t then)
{
    return then>0 && now>=then && now-then<=WX_TTL*1000000LL;
}

/* Owner association is session-local, tied to the full callsign with
   SSID and the observed site. A moving station cannot carry trust away. */
bool wx_matches(const wx_reference *r,const wx_site *s)
{
    if(s->source!=WX_APRS || !r->call[0] || strcmp(r->call,s->name)) return false;
    double d=r->lon-s->lon;
    float x=(d>180?d-360:d<-180?d+360:d)*cosf(s->lat*.017453293f),y=r->lat-s->lat;
    return (x*x+y*y)*111320.f*111320.f<=10000;
}

bool wx_aprs(wx_site *s,const aprs_packet_t *p,int64_t now)
{
    if(!p->weather || !p->position || p->killed || p->ambiguous ||
       !recent(now,p->heard_us) || !recent(now,p->position_us) || !fix(p->lat,p->lon)) return false;
    *s=(wx_site){.lat=p->lat,.lon=p->lon,.received=p->heard_us,.source=WX_APRS,.msl=true};
    snprintf(s->name,sizeof s->name,"%.11s",p->call);
    if(p->temperature_valid && p->temperature_f>=-112 && p->temperature_f<=158) {
        s->temp=lroundf((p->temperature_f-32)*500.f/9.f);
        s->flags|=WX_T;
    }
    if(p->humidity_valid && p->humidity>=0 && p->humidity<=100) {
        s->rh=p->humidity?p->humidity*100:10000;
        s->flags|=WX_H;
    }
    if(p->pressure_valid && p->pressure_tenths_hpa>=8000 && p->pressure_tenths_hpa<=11000) {
        s->pa=p->pressure_tenths_hpa*10;
        s->flags|=WX_P;
    }
    if(p->wind_valid && p->wind_mph>=0 && p->wind_mph<=300) {
        s->wind=lroundf(p->wind_mph*44.704f); s->flags|=WX_W;
    }
    if(p->gust_valid && p->gust_mph>=0 && p->gust_mph<=300) {
        s->gust=lroundf(p->gust_mph*44.704f); s->flags|=WX_G;
    }
    if(p->rain_valid && p->rain_hour_hundredths>=0 && p->rain_hour_hundredths<=999) {
        s->rain=lroundf(p->rain_hour_hundredths*25.4f); s->flags|=WX_R;
    }
    return s->flags!=0;
}

bool wx_sensor(wx_site *s,wx_home *pin,const lr433_msg_t *p,uint32_t hz,int64_t now)
{
    if(p->proto<LR433_P_ACURITE_TOWER || p->proto>LR433_P_FINEOFFSET_WH24 ||
       !pin->assigned || !fix(pin->lat,pin->lon) || !p->id[0] || !p->model[0] ||
       pin->channel!=p->channel || strncmp(pin->model,p->model,sizeof p->model) ||
       strncmp(pin->id,p->id,sizeof p->id)) return false;
    *s=(wx_site){.lat=pin->lat,.lon=pin->lon,.received=now,.trusted=true,
                 .source=hz>800000000?WX_915:WX_433};
    snprintf(s->name,sizeof s->name,"%.11s",p->id);
    if(p->temp_c>=-80 && p->temp_c<=70) { s->temp=lroundf(100*p->temp_c); s->flags|=WX_T; }
    if(p->humidity>=0 && p->humidity<=100) { s->rh=lroundf(100*p->humidity); s->flags|=WX_H; }
    if(p->wind_ms>=0 && p->wind_ms<=130) { s->wind=lroundf(100*p->wind_ms); s->flags|=WX_W; }
    if(p->rain_mm>=0 && p->rain_mm<=100000) {
        if(pin->have_rain && p->rain_mm>=pin->rain) {
            s->rain=lroundf(100*(p->rain_mm-pin->rain)); s->flags|=WX_R;
        }
        pin->rain=p->rain_mm; pin->have_rain=true;
    }
    return s->flags!=0;
}

bool wx_beam(wx_site *s,const lap_observation_t *p,int64_t received)
{
    if(p->source!=LAP_OBS_BEAM || !(p->flags&LAP_OBS_LOCATED) || !p->reporter ||
       (p->flags&LAP_OBS_REPLAY) || (!(p->flags&LAP_OBS_FIXED) && (p->fix_age>15 || p->error_m>100)) ||
       !fix(p->lat_e7/1e7,p->lon_e7/1e7)) return false;
    int v=p->value;
    if(!((p->metric==LAP_OBS_TEMP && v>=-4000 && v<=8500) ||
         (p->metric==LAP_OBS_HUM && v>=0 && v<=10000) ||
         (p->metric==LAP_OBS_PRESSURE && v>=30000 && v<=110000))) return false;
    if(s->site==p->reporter && s->source==WX_BEAM && s->boot==p->boot &&
       (int32_t)(p->seq-s->seq)<0) return false;
    if(s->source!=WX_BEAM || s->site!=p->reporter || s->boot!=p->boot || p->seq!=s->seq) {
        *s=(wx_site){.lat=p->lat_e7/1e7,.lon=p->lon_e7/1e7,.source=WX_BEAM,.received=received,
            .site=p->reporter,.boot=p->boot,.seq=p->seq,.trusted=(p->flags&LAP_OBS_FIXED) &&
            !(p->flags&LAP_OBS_UNVERIFIED),.name="BME280"};
    }
    if(p->metric==LAP_OBS_TEMP) { s->temp=v; s->flags|=WX_T; }
    if(p->metric==LAP_OBS_HUM) { s->rh=v; s->flags|=WX_H; }
    if(p->metric==LAP_OBS_PRESSURE) { s->pa=v; s->flags|=WX_P; }
    return true;
}

typedef struct { float x,y,d2; int v,i; } point;
static float cross(point a,point b) { return a.x*b.y-b.x*a.y; }
static bool near(point a,point b)
{
    float x=a.x-b.x,y=a.y-b.y;
    return x*x+y*y<=900;
}

bool wx_estimate_at(const wx_site *s,int n,int64_t now,double lat,double lon,
                    bool pressure,wx_estimate *out)
{
    if(n>WX_SITES || !fix(lat,lon)) return false;
    point a[WX_SITES];
    float scale=111.32f*cosf(lat*.017453293f);
    int count=0;
    for(int i=0;i<n;i++) {
        if(!s[i].trusted || !recent(now,s[i].received) ||
           !(pressure?(s[i].msl && (s[i].flags&WX_P)):s[i].flags&WX_T)) continue;
        double d=s[i].lon-lon;
        float x=(d>180?d-360:d<-180?d+360:d)*scale,y=(s[i].lat-lat)*111.32;
        float dd=x*x+y*y;
        if(!(dd<=900)) continue;
        int j=count++;
        while(j && a[j-1].d2>dd) { a[j]=a[j-1]; j--; }
        a[j]=(point){x,y,dd,pressure?s[i].pa:s[i].temp,i};
    }
    for(int i=0;i<count-2 && a[i].d2<=100;i++) for(int j=i+1;j<count-1;j++) {
        if(!near(a[i],a[j])) continue;
        float x=cross(a[i],a[j]);
        for(int k=j+1;k<count;k++) {
            float y=cross(a[j],a[k]),z=cross(a[k],a[i]);
            if(fabsf(x+y+z)<.0001f || !((x>=0 && y>=0 && z>=0)||(x<=0 && y<=0 && z<=0)) ||
               !near(a[i],a[k]) || !near(a[j],a[k])) continue;
            int lo=a[i].v,hi=lo;
            float sum=0,weight=0;
            int ids[]={i,j,k};
            for(int m=0;m<3;m++) {
                point p=a[ids[m]];
                if(p.v<lo)lo=p.v;
                if(p.v>hi)hi=p.v;
                float w=1.f/(p.d2<.01f?.01f:p.d2);
                sum+=p.v*w;weight+=w;
            }
            /* Do not smooth discontinuities larger than 12 C / 12 hPa. */
            if(hi-lo>1200) continue;
            *out=(wx_estimate){lroundf(sum/weight),hi-lo,{a[i].i,a[j].i,a[k].i}};
            return true;
        }
    }
    return false;
}

static bool leap(int y) { return !(y%4) && (y%100 || !(y%400)); }
bool wx_same(wx_alert *out,const same_alert_t *msg,int location,uint32_t utc)
{
    if(!utc || msg->test || location<0 || location>=msg->location_count || location>=SAME_LOCATIONS ||
       !msg->day || msg->day>366 || msg->hour>23 || msg->minute>59) return false;
    time_t t=utc;
    struct tm tm;
    if(!split_utc(t,&tm))return false;
    int year=tm.tm_year+1900;
    int days=tm.tm_yday+1-msg->day;
    if(days< -360) days+=365+leap(--year);
    if(msg->day>365+leap(year))return false;
    int age=days*1440+tm.tm_hour*60+tm.tm_min-msg->hour*60-msg->minute;
    if(age<0 || age>=msg->valid_minutes) return false;
    uint32_t code=msg->locations[location];
    *out=(wx_alert){.code=code,.expires=utc-tm.tm_sec+(msg->valid_minutes-age)*60,
                    .partial=code>=100000};
    memcpy(out->event,msg->event,3);
    return true;
}

int wx_radar_age(const uat_weather_block_t *b,uint32_t utc,int64_t now)
{
    if(!b->valid || !utc || (b->product!=63 && b->product!=64) || b->scale>2 ||
       b->hour>23 || b->minute>59 || b->received_us<=0 || now<b->received_us ||
       now-b->received_us>UAT_RADAR_MAX_AGE_US) return -1;
    int age=(utc%86400+86400-b->hour*3600-b->minute*60)%86400;
    if(age>1200 || age+60<(now-b->received_us)/1000000) return -1;
    if(b->month || b->day) {
        time_t t=utc-age;
        struct tm tm;
        if(!split_utc(t,&tm) || tm.tm_mon+1!=b->month || tm.tm_mday!=b->day) return -1;
    }
    return age;
}

int wx_radar_at(const uat_weather_block_t *b,int n,double lat,double lon,
                uint32_t utc,int64_t now,int *age)
{
    int level=-1,best=0,seconds=0;
    for(int i=0;i<n;i++) {
        const uat_weather_block_t *p=b+i;
        double dx=lon-p->west;
        if(dx<0) dx+=360;
        if(!(lat<=p->north && lat>p->north-p->height && dx>=0 && dx<p->width))continue;
        int t=wx_radar_age(p,utc,now);
        if(t<0) continue;
        int rank=(p->product==63?8:4)-p->scale;
        if(rank<best || (rank==best && t>=seconds))continue;
        int x=dx*32/p->width,y=(p->north-lat)*4/p->height;
        if(x>=32 || y>=4)continue;
        best=rank;seconds=t;level=p->pixels[y*32+x];
    }
    if(age)*age=level<0?-1:seconds;
    return level;
}
