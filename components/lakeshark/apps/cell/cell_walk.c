/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cell_walk.h"
#include "cell_core.h"
#include <math.h>
#include <string.h>

/* An OFDM signal peaks 10 to 12 dB over its average, and a wide capture adds
 * whatever its neighbours send: 12 codes on each of I and Q leave 20 dB. */
#define AIM 12.f
#define QUIET 2.5f
#define RAIL_SOME .002f
#define RAIL_MUCH .02f

static float codes(float ac_power){return sqrtf((ac_power>0?ac_power:0)/2);}
bool cell_gain_good(float ac_power,float rail){return codes(ac_power)>=QUIET && rail<RAIL_MUCH;}
int cell_gain_next(int db,float ac_power,float rail)
{
    float level=codes(ac_power),want=level>.05f?20*log10f(AIM/level):40;
    if(want>40)want=40;
    /* Clipped samples hide how strong the signal really is. */
    if(rail>RAIL_MUCH && want>-12)want=-12;
    else if(rail>RAIL_SOME && want>-6)want=-6;
    if(want>-4 && want<4)return db;             /* near enough: leave it be */
    int next=db+2*(int)lroundf(want/2);
    return next<CELL_GAIN_LOW?CELL_GAIN_LOW:next>CELL_GAIN_HIGH?CELL_GAIN_HIGH:next;
}
int cell_gain_setting(int db){return db*5;}

void cell_walk_begin(cell_walk_t *w){memset(w,0,sizeof(*w));w->gain=CELL_GAIN_START;}
bool cell_walk_add(cell_walk_t *w,uint32_t hz)
{
    for(unsigned i=0;i<w->n;i++)if(w->stop[i].hz==hz)return true;
    if(w->n>=CELL_WALK_MAX)return false;
    w->stop[w->n++]=(cell_stop_t){.hz=hz};
    return true;
}
bool cell_walk_next(cell_walk_t *w,uint32_t *hz,int *gain_db)
{
    if(!w->n)return false;
    if(!w->started)w->started=true;
    else if(!w->again) {
        for(unsigned tried=0;tried<=w->n;tried++) {
            if(++w->at>=w->n){w->at=0;w->round++;}
            if(w->stop[w->at].quiet<2 || (w->round+w->at)%4==0)break;
        }
        w->extra=0;w->regained=false;
    }
    w->again=false;
    const cell_stop_t *s=&w->stop[w->at];
    *hz=s->hz;*gain_db=s->gain?s->gain:w->gain;
    return true;
}
void cell_walk_done(cell_walk_t *w,bool usable,unsigned cells,unsigned unread,float ac_power,float rail)
{
    if(!usable || !w->n)return;
    cell_stop_t *s=&w->stop[w->at];
    const int used=s->gain?s->gain:w->gain,next=cell_gain_next(used,ac_power,rail);
    s->checked=true;
    s->gain=(uint8_t)next;w->gain=next;
    /* Too quiet or clipped, and nothing read: at once again, a single time. */
    if(!cell_gain_good(ac_power,rail) && next!=used && (!cells || unread) && !w->regained) {
        w->regained=w->again=true;return;
    }
    if(cells)s->quiet=0;
    else if(s->quiet<250 && !w->extra)s->quiet++;
    if(unread && w->extra<(s->stuck?1u:(unsigned)CELL_WALK_EXTRA)){w->extra++;w->again=true;return;}
    s->stuck=unread!=0;
}

uint32_t cell_walk_covered(cell_walk_t *w,uint32_t planned)
{
    for(unsigned i=0;i<w->n;i++) {
        cell_stop_t *s=&w->stop[i];
        if(!s->checked)planned&=~cell_rows_at(s->hz);
        s->checked=false;
    }
    return planned;
}
