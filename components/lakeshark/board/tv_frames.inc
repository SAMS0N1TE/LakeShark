/* Single decoder writer, multiple readers. Metadata alone is protected by
 * the spinlock. Never write into a published or leased buffer. */
#include "tv_lab.h"
#include "../core/ls_mem_plain.h"
#include "tv_logo.inc"
static bool station_logo;
static void stamp_logo(uint16_t *dst,int w,int h,int turn,int f)
{
    if(!dst||f<0||f>=24)return;
    bool small=w<576;
    int x0=w-(small?70:105),y0=h-(small?43:64);
    for(int i=logo_start[f];i<logo_start[f+1];i++){
        int start=logo_run[i][0],len=logo_run[i][1];
        int x=start%96,y=start/96;
        y=y0+(small?y*2/3:y);
        for(int j=x;j<x+len;j++){
            int k=x0+(small?j*2/3:j);
            dst[turn>0?(w-1-k)*h+y:turn<0?k*h+h-1-y:y*w+k]=logo_run[i][2];
        }
    }
}
static portMUX_TYPE frame_lock=portMUX_INITIALIZER_UNLOCKED;
static struct {
    uint16_t *pixels,*turned;
    int turn;
    uint16_t width, height,stamp;
    unsigned phase;
    unsigned leases;
    uint32_t serial;
    int64_t due;
    bool pending,writing;
} frames[10];
/* A picture on the glass, one being drawn over it, one being written and two
   waiting for their time. With less room than ten slots need it plays with
   what it got; the next start asks for the rest again. */
#define TV_SLOTS_MIN 5
#define TV_SLOT_BYTES (576*324*2)
/* What the first picture asks for after the start: the H.264 queue, its five
   stages and the conversion buffer (tv_av.inc). Slots may not eat it, or the
   station is heard and no picture comes. */
#define TV_LATER_BYTES (1200u<<10)
static unsigned front, frame_serial;
/* Under frame_lock. */
static bool slot_idle(unsigned i)
{
    return i!=front&&frames[i].pixels&&!frames[i].writing&&!frames[i].leases&&!frames[i].pending;
}
/* The lease pins the ordinary picture and its optional pre-rotated
 * copy together. Other clients still see the usual row-major RGB565. */
const uint16_t *tv_turned_picture(const uint16_t *src,int turn)
{
    const uint16_t *out=NULL;
    portENTER_CRITICAL(&frame_lock);
    for(int i=0;i<10;i++)if(frames[i].pixels==src&&frames[i].leases&&frames[i].turn==turn){
        out=frames[i].turned;break;
    }
    portEXIT_CRITICAL(&frame_lock);
    return out;
}
static unsigned bulk_count,bulk_w,bulk_h;
void tv_bulk_hit(int w,int h){bulk_count++;bulk_w=w;bulk_h=h;}
static bool frame_ready;
static int staging_id=-1;
static unsigned staging_width, staging_mask;
/* Decode into an unleased slot. A short queue keeps the radio clock
 * separate from JPEG completion. Publication is timed to the UI read. */
static uint16_t tv_stamp;
static uint8_t tv_period;
static unsigned pace_ms=150,pace_late;
/* The receiver knobs are tv_knobs (tv_rx.h): the receive task reads two of them. */
static int64_t pace_due;
static uint16_t pace_stamp;
static unsigned work_slot;
typedef struct {
    int64_t last,sum,squares;
    unsigned n,lo,hi;
} intervals_t;
static intervals_t arrival,present;
static uint32_t taken;
#define PANEL_TIMES 1536
static uint32_t *panel_dt,panel_total,panel_serial,panel_first_ms;
static int64_t panel_time,panel_reset_at;
static uint32_t tv_ph[5];
/* Independent from manual resets of the raw interval log. */
EXT_RAM_BSS_ATTR static uint32_t panel_marks[96];
static uint32_t panel_cursor,panel_valid;
static unsigned last_two_seconds(uint32_t ms)
{
    unsigned n=0;
    portENTER_CRITICAL(&frame_lock);
    while(n<panel_valid&&ms-panel_marks[(panel_cursor+95-n)%96]<2000)n++;
    portEXIT_CRITICAL(&frame_lock);
    return n;
}
static void panel_reset(void)
{
    portENTER_CRITICAL(&frame_lock);
    bulk_count=0;panel_total=panel_first_ms=0;memset(tv_ph,0,sizeof(tv_ph));panel_time=0;
    panel_serial=frame_serial;panel_reset_at=esp_timer_get_time();
    portEXIT_CRITICAL(&frame_lock);
}
/* Called only after a lit TUI has sent the actual image to the panel. */
static void sync_present(uint16_t stamp,unsigned phase,int64_t now);
void tv_panel_presented(uint32_t serial,uint32_t service,uint32_t input,uint32_t draw,uint32_t blit)
{
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&frame_lock);
    uint16_t stamp=0;unsigned phase=0;bool matched=false;
    if(panel_dt&&frame_ready&&serial&&serial!=panel_serial){
        for(int k=0;k<10;k++)if(frames[k].serial==serial){
            stamp=frames[k].stamp;phase=frames[k].phase;matched=true;break;
        }
        panel_marks[panel_cursor]=now/1000;
        panel_cursor=(panel_cursor+1)%96;
        if(panel_valid<96)panel_valid++;
        tv_ph[0]++;tv_ph[1]+=service;tv_ph[2]+=input;tv_ph[3]+=draw;tv_ph[4]+=blit;
        if(panel_time)panel_dt[panel_total++%PANEL_TIMES]=now-panel_time;
        else panel_first_ms=(now-panel_reset_at)/1000;
        panel_time=now;panel_serial=serial;
    }
    portEXIT_CRITICAL(&frame_lock);
    if(matched)sync_present(stamp,phase,now);
}
static void panel_report(void)
{
    printf("TVLAB uptime %lld %u %lld\n",panel_reset_at/1000,(unsigned)panel_first_ms,esp_timer_get_time()/1000);
    printf("TVLAB phases %u %u %u %u %u\n",(unsigned)tv_ph[0],(unsigned)tv_ph[1],(unsigned)tv_ph[2],(unsigned)tv_ph[3],(unsigned)tv_ph[4]);
    printf("TVLAB bulk %u %u %u\n",bulk_count,bulk_w,bulk_h);
    unsigned count=panel_total,first=panel_first_ms;
    unsigned n=count>PANEL_TIMES?PANEL_TIMES:count;
    printf("TVLAB panel %u %u %u\n",count,n,first);
    for(unsigned i=0;i<n;i+=15){
        printf("TVLAB dt");
        for(unsigned j=i;j<i+15&&j<n;j++)
            printf(" %u",(unsigned)panel_dt[(count-n+j)%PANEL_TIMES]);
        printf("\n");
    }
}
static void mark_interval(intervals_t *v,int64_t now)
{
    if(v->last){
        unsigned d=now-v->last;
        if(!v->n||v->lo>d)v->lo=d;
        if(v->hi<d)v->hi=d;
        v->n++;v->sum+=d;v->squares+=(int64_t)d*d;
    }
    v->last=now;
}
static void pace_clear(void)
{
    portENTER_CRITICAL(&frame_lock);
    for(int i=0;i<10;i++)frames[i].pending=false;
    arrival=present=(intervals_t){0};pace_late=pace_due=staging_mask=0;
    taken=frame_serial;
    portEXIT_CRITICAL(&frame_lock);
}
static void present_at(int64_t now)
{
    int next=-1;
    for(int i=0;i<10;i++)if(frames[i].pending&&frames[i].due<=now+1000){
        if(next<0||frames[i].due>frames[next].due)next=i;
        frames[i].pending=false;
    }
    if(next<0)return;
    front=next;frame_ready=true;
    if(!++frame_serial)frame_serial++;
    frames[front].serial=frame_serial;
}
int tv_wait_ms(int delay)
{
    if(delay>24)delay=24;
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&frame_lock);
    for(int i=0;i<10;i++)if(frames[i].pending){
        int dt=(frames[i].due-now)/1000;
        if(dt<delay)delay=dt;
    }
    portEXIT_CRITICAL(&frame_lock);
    return delay<2?2:delay;
}
static bool frame_buffers(void)
{
    if(!panel_dt)panel_dt=ls_mem_plain(heap_caps_calloc(PANEL_TIMES,sizeof(uint32_t),MALLOC_CAP_SPIRAM));
    for(int i=0;i<10;i++){
        if(frames[i].pixels)continue;
        const bool room=heap_caps_get_free_size(MALLOC_CAP_SPIRAM)>=TV_SLOT_BYTES+TV_LATER_BYTES;
        if(room)frames[i].pixels=ls_mem_plain(heap_caps_aligned_alloc(128,TV_SLOT_BYTES,MALLOC_CAP_SPIRAM));
        if(!frames[i].pixels&&i<TV_SLOTS_MIN)return false;
    }
    staging_mask=0;
    return true;
}
bool tv_lab_frame_acquire(tv_lab_frame_t *out)
{
    if(!out)return false;
    portENTER_CRITICAL(&frame_lock);
    int64_t now=esp_timer_get_time();
    present_at(now);
    bool ready=frame_ready;
    if(ready&&taken!=frame_serial){
        mark_interval(&present,now);
        taken=frame_serial;
    }
    if(ready){
        frames[front].leases++;
        *out=(tv_lab_frame_t){frames[front].pixels,frames[front].width,
                             frames[front].height,frames[front].serial};
    }else *out=(tv_lab_frame_t){0};
    portEXIT_CRITICAL(&frame_lock);
    return ready;
}
void tv_lab_frame_release(tv_lab_frame_t *frame)
{
    if(!frame||!frame->pixels)return;
    portENTER_CRITICAL(&frame_lock);
    for(int i=0;i<10;i++){
        if(frame->pixels==frames[i].pixels&&frame->serial==frames[i].serial&&frames[i].leases)
            frames[i].leases--;
    }
    portEXIT_CRITICAL(&frame_lock);
    *frame=(tv_lab_frame_t){0};
}
extern bool ls_tui_video_step(const uint16_t *);
static unsigned tv_menu_interval=90;
unsigned tv_menu_ms(void){return tv_menu_interval;}
bool tv_refresh_video(uint32_t poll_us)
{
    int64_t start=esp_timer_get_time();
    tv_lab_frame_t view;
    if(!tv_lab_frame_acquire(&view))return false;
    bool changed=view.serial!=panel_serial;
    bool ok=!changed||ls_tui_video_step(view.pixels);
    if(changed&&ok)tv_panel_presented(view.serial,poll_us,0,0,esp_timer_get_time()-start);
    tv_lab_frame_release(&view);
    return ok;
}
static void frame_stage(int id,int part,unsigned width,unsigned height,const void *src)
{
    if(staging_id!=id||staging_width!=width){
        staging_id=id;staging_width=width;staging_mask=0;
    }
    portENTER_CRITICAL(&frame_lock);
    if(!staging_mask){
        for(work_slot=0;work_slot<10;work_slot++)
            if(slot_idle(work_slot))break;
    }
    unsigned back=work_slot;
    portEXIT_CRITICAL(&frame_lock);
    if(back==10){staging_mask=0;pace_late++;return;}
    if(tv_knobs.half_res&&width==576){
        const uint16_t *p=src;
        width/=2;height/=2;
        uint16_t *dst=frames[back].pixels+part*width*height;
        for(unsigned y=0;y<height;y++)for(unsigned x=0;x<width;x++)
            dst[y*width+x]=p[y*width*4+2*x];
    }else memcpy(frames[back].pixels+part*width*height,src,width*height*2);
    staging_mask|=1u<<part;
    if(staging_mask!=3)return;
    staging_mask=0;
    if(station_logo)stamp_logo(frames[back].pixels,width,2*height,0,0);
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&frame_lock);
    mark_interval(&arrival,now);
    frames[back].turn=0;frames[back].stamp=tv_stamp;frames[back].phase=0;
    frames[back].width=width;frames[back].height=2*height;
    if(tv_period&&pace_ms){
        unsigned dt=(uint16_t)(tv_stamp-pace_stamp);
        if(!pace_due||!dt||dt>2000)pace_due=now+1000*pace_ms;
        else pace_due+=1000*dt;
        if(pace_due<now-5000||pace_due>now+1000*(pace_ms+160)){
            pace_late++;
            if(pace_due<now-100000||pace_due>now+1000*(pace_ms+160))
                pace_due=now+1000*pace_ms;
        }
        pace_stamp=tv_stamp;
        frames[back].due=pace_due;
    }else frames[back].due=now;
    frames[back].pending=true;
    present_at(now);
    portEXIT_CRITICAL(&frame_lock);
}
static void pace_report(void)
{
    portENTER_CRITICAL(&frame_lock);
    intervals_t stats[2]={arrival,present};
    portEXIT_CRITICAL(&frame_lock);
    for(int i=0;i<2;i++){
        intervals_t v=stats[i];
        double mean=v.n?(double)v.sum/v.n:0;
        double var=v.n?(double)v.squares/v.n-mean*mean:0;
        unsigned avg=(mean+5)/10,sd=(sqrt(var>0?var:0)+5)/10;
        printf("TVLAB %s %u %u %u.%02u %u.%02u %u %u %u\n",i?"present":"arrival",pace_ms,v.n,
            avg/100,avg%100,sd/100,sd%100,v.lo,v.hi,pace_late);
    }
}
