enum { P25_NAC, P25_TG, P25_UNIT, DMR_DEST, BENCH_SRC, BENCH_DST, BENCH_DELAY };
static void reset_dmr_rx(void) {
    reset_signal();
    memset(&last_burst,0,sizeof last_burst);
}
static void edit_id(int index) {
    if(id_dialog>0 || say.dialog>0 || ptt.mic)return;
    id_field=index;
    char value[12];
    if(index>=BENCH_SRC) {
        unsigned n=index==BENCH_SRC?bench.source:index==BENCH_DST?bench.destination:(unsigned)bench.delay_us;
        snprintf(value,sizeof value,"%u",n);
        id_dialog=lap_text_input(index==BENCH_SRC?"DMR radio ID":index==BENCH_DST?"DMR TX destination":"Launch delay / 0-800 us",
                                 value,index==BENCH_DELAY?3:8,0);
    } else if(index==DMR_DEST) {
        snprintf(value,sizeof value,"%u",dmr_group.unit);
        id_dialog=lap_text_input("DMR destination / 0 for any",value,8,0);
    } else {
        snprintf(value,sizeof value,index==P25_NAC?"%03X":"%u",
                 index==P25_NAC?group.nac:index==P25_TG?group.tg:group.unit);
        id_dialog=lap_text_input(index==P25_NAC?"NAC / hex 000-FFF":index==P25_TG?"Talkgroup / 1-65535":"Unit ID / 1-16777215",
                                  value,index==P25_NAC?3:index==P25_TG?5:8,0);
    }
    if(id_dialog<=0)note("Keyboard busy");
}
static void poll_id(void) {
    if(id_dialog<=0)return;
    char buf[12]={0};int choice=0;
    int rc=lap_dialog_poll(id_dialog,buf,sizeof buf,&choice);
    if(!rc)return;
    id_dialog=0;
    if(rc!=1 || !buf[0])return;
    unsigned v=0,base=id_field==P25_NAC?16:10;
    for(int i=0;buf[i];i++) {
        int c=buf[i];
        if(c>='a' && c<='f')c-=32;
        unsigned digit=c>='0' && c<='9'?c-'0':c>='A' && c<='F'?c-'A'+10:16;
        if(digit>=base){note("Invalid digit");return;}
        v=v*base+digit;
    }
    if((!v && (id_field==P25_TG || id_field==P25_UNIT)) ||
       v>(id_field==P25_NAC?4095u:id_field==P25_TG?65535u:16777215u)) {
        note("ID out of range");return;
    }
    if(id_field>=BENCH_SRC) {
        if(id_field==BENCH_DELAY) {
            if(v>800){note("Delay out of range");return;}
            bench.delay_us=v;
        } else if(!v) {note("Enter nonzero ID");return;}
        else if(id_field==BENCH_SRC) bench.source=v;
        else bench.destination=v;
        note("DMR test updated");return;
    }
    if(id_field==DMR_DEST) {
        if(v!=dmr_group.unit) {
            dmr_group.unit=v;
            reset_dmr_rx();
        }
        note(v?"DMR destination set":"DMR / any destination");
        return;
    }
    if(id_field==P25_NAC)group.nac=v;
    else if(id_field==P25_TG)group.tg=v;
    else {group.unit=v;unit_edited=true;}
    reset_signal();note("P25 ID set");
}
static void dmr_filter(uint16_t nac) {
    if(dmr_group.nac==nac)return;
    dmr_group.nac=nac;
    reset_dmr_rx();
}
static void dmr_pick_cc(int i) {
    if(i<0 || i>16)return;
    dmr_filter((dmr_group.nac & ~(LAP_DMR_ANY_CC|15u)) | (i?(unsigned)(i-1):LAP_DMR_ANY_CC));
}
static void dmr_pick_slot(int i) {
    if(i<0 || i>2)return;
    dmr_filter((dmr_group.nac & ~(LAP_DMR_ANY_SLOT|LAP_DMR_SLOT_2)) |
               (i==0?LAP_DMR_ANY_SLOT:i==2?LAP_DMR_SLOT_2:0));
}
static unsigned dmr_slot(void) {
    return (dmr_group.nac & LAP_DMR_ANY_SLOT)?0:(dmr_group.nac & LAP_DMR_SLOT_2)?2:1;
}
static const char *dmr_cc_text(char value[12]) {
    if(dmr_group.nac & LAP_DMR_ANY_CC)return "Any";
    snprintf(value,12,"%u",(unsigned)(dmr_group.nac & 15u));
    return value;
}
static const char *dmr_slot_text(void) {
    unsigned selected=dmr_slot();
    return selected==0?"Any":selected==1?"TS1":"TS2";
}
static const char *dmr_dest_text(char value[12]) {
    if(!dmr_group.unit)return "Any";
    snprintf(value,12,"%u",dmr_group.unit);
    return value;
}
static void choose_dmr_filter(int i) {
    if(i==0) {
        if(!lap_picker_open("DMR COLOR CODE",dmr_pick_cc)) return;
        lap_picker_add("Any","All color codes");
        for(int cc=0;cc<16;cc++) {
            char value[4];
            snprintf(value,sizeof value,"%u",(unsigned)cc);
            lap_picker_add(value,NULL);
        }
        lap_picker_select(dmr_group.nac & LAP_DMR_ANY_CC?0:(dmr_group.nac & 15)+1);
    } else if(i==1) {
        if(!lap_picker_open("DMR TIME SLOT",dmr_pick_slot)) return;
        lap_picker_add("Any","Both time slots");
        lap_picker_add("TS1","Time slot 1");
        lap_picker_add("TS2","Time slot 2");
        lap_picker_select(dmr_slot());
    } else edit_id(DMR_DEST);
}
#include "dmr_bench.h"
static bool p25_data_shows_ids(void) {
    return page!=MESSAGES && prefs.view==DATA && plot.h>=8 && (!ptt.mic || together);
}
static bool p25_voice_shows_local(void) {
    return page!=RADIO && page!=MESSAGES && !ptt.mic && !p25_data_shows_ids() &&
           views.w>=20 && faces[TX].h-views.h>=5;
}
static const lap_p25_stats_t *p25_received(void) {
    if(digi.nid) return &digi;
    return last_burst.ldu && last_burst.nid?&last_burst:NULL;
}
static bool p25_receiving(const lap_p25_stats_t *stats) {
    return stats==&digi && passing;
}
static void p25_ids(face_t f,int y,const char *label,uint16_t nac,uint16_t tg,uint32_t unit,uint8_t ink) {
    char talkgroup[6]="--",id[11]="--";
    if(tg) snprintf(talkgroup,sizeof talkgroup,"%u",tg);
    if(unit) snprintf(id,sizeof id,"%u",unit);
    lap_printf(f.x+2,y,ink,f.w>=40?"%-5s NAC %03X  TG %s  ID %s":"%-5s %03X TG %s ID %s",
               label,nac,talkgroup,id);
}
static void p25_data(face_t f) {
    int x=f.x+2,y=f.y;
    bool held=!digi.nid && !digi.ldu && last_burst.ldu;
    const lap_p25_stats_t *stats=held?&last_burst:&digi;
    const char *marks_log=held?last_blocks:block_log;
    lap_ui_bezel(f.x,y,f.w,f.h,held?" P25 / C4FM / LAST BEFORE GAP ":" P25 / C4FM ");
    if(f.h<5)return;
    lap_printf(x,y+1,ATTR(LAP_CYAN),"SYNC %u   NID %u   HDU %u",stats->sync,stats->nid,stats->hdu);
    lap_printf(x,y+2,ATTR(LAP_YELLOW),"LDU %u   CLEAR %u   AF %u",stats->ldu,stats->clear,stats->frames);
    lap_printf(x,y+3,LAP_UI_TEXT,"FIX %u   ERR %u   MUTE %u",stats->fixed,stats->errors,stats->muted);
    if(f.h<8)return;
    p25_ids(f,y+5,"LOCAL",group.nac,group.tg,group.unit,LAP_UI_TEXT);
    const lap_p25_stats_t *call=p25_received();
    if(call) p25_ids(f,y+6,p25_receiving(call)?"RX":"LAST",call->nac,call->tg,call->unit,ATTR(LAP_GREEN));
    else lap_put_str(x,y+6,"No received call",LAP_UI_DIM);
    if(f.h>=10)lap_printf(x,y+8,LAP_UI_DIM,"AFC %d Hz   GAP %u   DROP %u",stats->offset,gaps,skipped);
    if(f.h>=14 && f.w>=36) {
        lap_put_str(x,y+10,"CLEAR",ATTR(LAP_CYAN));
        if(stats->ldu) {
            int n=f.w-18,filled=(int)((uint64_t)stats->clear*n/stats->ldu);
            for(int k=0;k<n;k++)lap_put_cell(x+6+k,y+10,LAP_SEXT(0x0c),
                k<filled?ATTR(LAP_GREEN):ATTR(LAP_YELLOW));
            lap_printf(x+7+n,y+10,LAP_UI_TEXT,"%3u%%",(unsigned)((uint64_t)stats->clear*100/stats->ldu));
        } else lap_put_str(x+6,y+10,"--",LAP_UI_DIM);
        int count=f.w-11;
        if(count>32)count=32;
        if(f.h>=16 && stats->ldu) {
            lap_put_str(x,y+11,"LDUs",LAP_UI_DIM);
            unsigned start=stats->ldu>(unsigned)count?stats->ldu-count:0;
            for(unsigned k=start;k<stats->ldu;k++) {
                char c=marks_log[k%32];
                lap_put_cell(x+6+(int)(k-start),y+11,c?c:'?',
                             c=='='?ATTR(LAP_GREEN):c=='X'?ATTR(LAP_RED):ATTR(LAP_YELLOW));
            }
            trace(x,y+12,f.w-4,f.h-13);
        } else trace(x,y+11,f.w-4,f.h-12);
    }
}
static const lap_p25_stats_t *dmr_received(void) {
    if(digi.ldu || digi.nid || digi.unit || digi.hdu)return &digi;
    return last_burst.ldu || last_burst.nid || last_burst.unit || last_burst.hdu?&last_burst:NULL;
}
static void dmr_call_line(int x,int y,const lap_p25_stats_t *call) {
    bool live=call==&digi && passing;
    const char *label=call->alg?"MUTED":live?"LIVE":"LAST";
    uint8_t ink=call->alg?ATTR(LAP_YELLOW):live?ATTR(LAP_GREEN):LAP_UI_DIM;
    const char *slot=call->duid==1?"TS1":call->duid==2?"TS2":"TS --";
    lap_printf(x,y,ink,"%s CC %u %s",label,call->nac,slot);
}
static void dmr_ids(face_t f,int y,const lap_p25_stats_t *call,bool split) {
    int x=f.x+2;
    char src[9]="--",dst[9]="--";
    if(call->unit)snprintf(src,sizeof src,"%u",call->unit & 0xffffffu);
    if(call->hdu)snprintf(dst,sizeof dst,"%u",call->hdu & 0xffffffu);
    lap_printf(x,y,ATTR(LAP_CYAN),split?"SRC %s":"SRC %s  DST %s",src,dst);
    if(split)lap_printf(x,y+1,ATTR(LAP_CYAN),"DST %s",dst);
}
static void dmr_filters(face_t f,int y,bool split) {
    char cc[12],dest[12];
    int x=f.x+2;
    const char *color=dmr_cc_text(cc),*slot=dmr_slot_text(),*dst=dmr_dest_text(dest);
    lap_printf(x,y,ATTR(LAP_YELLOW),split?"CC %s  SLOT %s":"CC %s  SLOT %s  DEST %s",color,slot,dst);
    if(split)lap_printf(x,y+1,ATTR(LAP_YELLOW),"DEST %s",dst);
}
static void dmr_voice(face_t f) {
    int x=f.x+2,y=f.y+1;
    const lap_p25_stats_t *call=dmr_received();
    bool data=prefs.view==DATA && plot.h>=5;
    lap_ui_bezel(f.x,f.y,f.w,f.h,data?" AUDIO ":" CALL DETAILS ");
    if(call && !data) {
        dmr_call_line(x,y,call);
        dmr_ids(f,y+1,call,f.w<30);
    } else if(!call && !data) dmr_filters(f,y,true);
    else trace(x,y,f.w-4,f.h-2);
}
static const lap_p25_stats_t *dmr_counts(void) {
    return digi.sync || !last_burst.sync?&digi:&last_burst;
}
static void dmr_bursts(face_t f,int y,const lap_p25_stats_t *stats) {
    char counts[46];
    snprintf(counts,sizeof counts,"SYNC %u  HDR %u  VOICE %u",stats->sync,stats->nid,stats->ldu);
    lap_printf(f.x+2,y,ATTR(LAP_CYAN),"%.*s",f.w-4,counts);
}
static void dmr_compact_data(face_t f) {
    const lap_p25_stats_t *call=dmr_received();
    dmr_filters(f,f.y,false);
    if(call) {
        int row=f.y+1;
        if(f.h>=3)dmr_call_line(f.x+2,row++,call);
        dmr_ids(f,row,call,false);
    } else dmr_bursts(f,f.y+1,dmr_counts());
}
static void dmr_data(face_t f) {
    int x=f.x+2,y=f.y;
    const lap_p25_stats_t *stats=dmr_counts();
    const lap_p25_stats_t *call=dmr_received();
    lap_ui_bezel(f.x,y,f.w,f.h," CALL DETAILS ");
    if(f.h<5)return;
    dmr_filters(f,y+1,false);
    if(call) {
        dmr_call_line(x,y+2,call);
        dmr_ids(f,y+3,call,false);
    }
    if(f.h>=6)
        dmr_bursts(f,y+4,stats);
    if(f.h>=7)
        lap_printf(x,y+5,ATTR(LAP_GREEN),"CLEAR %u  AUDIO %u",stats->clear,stats->frames);
    if(f.h>=8)
        lap_printf(x,y+6,ATTR(LAP_YELLOW),"MUTE %u  ERR %u",stats->muted,stats->errors);
    if(f.h>=10) {
        lap_printf(x,y+8,LAP_UI_DIM,"AFC %d Hz   GAP %u   DROP %u",stats->offset,gaps,skipped);
        if(f.h>=12)trace(x,y+9,f.w-4,f.h-10);
    }
}
