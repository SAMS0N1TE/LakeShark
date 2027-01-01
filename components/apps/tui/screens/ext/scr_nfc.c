#include "../../ls_tui_screen.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_tui_ui.h"
#include "../../ls_keyboard.h"
#include "../../ls_field.h"
#include "../../ls_motion.h"
#include "ls_nfc_suite.h"
#include "nfc_tags.h"
#include "ls_mixrf.h"
#include "../../ls_app.h"
#include "nfc_classic.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include "ls_textpack.h"
#include "../../ls_slide.h"
#include "scr_sq_kit.h"
#include "../../ls_text.h"
#ifndef NFC_DIR
#define NFC_DIR "/sdcard/nfc"
#endif
EXT_RAM_BSS_ATTR static ls_nfc_suite_status_t card;
static unsigned selected_block;
static bool detail,key_b;
static int focus=-1,slot;
static char feedback[96];
static tui_rect cells;
static ls_slide_pick_t slide;
static unsigned columns,page_first;
static unsigned cell_width=5,cell_height=1,page_size=256;
static bool portrait;
static tui_rect back;
EXT_RAM_BSS_ATTR static uint8_t previous_state[256];
EXT_RAM_BSS_ATTR static int64_t block_changed[256];
static void page_move(int direction){int next=(int)selected_block+direction*(int)page_size;if(next<0)next=0;if(next>=card.blocks)next=card.blocks?card.blocks-1:0;selected_block=next;focus=-1;}
static void key_done(const char *value){snprintf(feedback,sizeof(feedback),"%s",(card.identified?ls_nfc_suite_sector_key(ls_classic_sector(selected_block),key_b,value):ls_nfc_suite_key(key_b,value))?"Key set in RAM; press READ to use it":"Key requires exactly 12 hex digits; stop scan before editing");}
static void action(int i){
 bool ok=true;feedback[0]=0;
 if(i==0)ok=ls_nfc_suite_start(false);
 if(i==1)ok=ls_nfc_suite_start(true);
 if(i==2)ls_nfc_suite_stop();
 if(i==3)detail=!detail;
 if(i==4||i==5){key_b=i==5;char title[40];if(card.identified)LS_SNPRINTF(t_scr_nfc_sector_u_key_c, title,sizeof(title),"SECTOR %u KEY %c / 12 HEX",ls_classic_sector(selected_block),key_b?'B':'A');else LS_SNPRINTF(t_scr_nfc_default_key_c_12, title,sizeof(title),"DEFAULT KEY %c / 12 HEX",key_b?'B':'A');ls_keyboard_open(title,"",12,key_done);}
 if(i==6){char t[64];if(nfct_save_classic(t,sizeof(t)))snprintf(feedback,sizeof(feedback),"%s",t);ok=ls_nfc_suite_save();}
 if(i==7){char note[240],uid[32]={0};for(unsigned n=0;n<card.uid_len;n++)snprintf(uid+n*2,sizeof(uid)-n*2,"%02X",card.uid[n]);LS_SNPRINTF(fmt_scr_nfc_nfc_uid_atqa_sak, note,sizeof(note),"NFC UID %s ATQA %04X SAK %02X. Verified blocks %u/%u; authentication attempts %lu, successful %lu. Unread bytes remain unknown.",uid,card.atqa,card.sak,card.read_blocks,card.blocks,(unsigned long)card.attempts,(unsigned long)card.auth_ok);ok=ls_field_mark_radio("NFC card survey",note,LS_FIELD_NFC,13560000,card.read_blocks);}
 if(!ok){
  if(i==0 || i==1 || i==6){ls_nfc_suite_snapshot(&card);snprintf(feedback,sizeof(feedback),"%s",card.status);}
  else LS_SNPUTS(t_scr_nfc_not_accepted_finish_stop, feedback, sizeof(feedback), "Not accepted: finish/stop current operation or identify a card first");
 }
}
static void saved_read(void);
static void enter(void){if(ls_tui_is_square())saved_read();focus=-1;slot=0;selected_block=0;detail=false;feedback[0]=0;}
/* ------------------------------------------------------ a square face -- */

/* The card as the reader knows it: its number, every block by what became of
   it, sixteen to a line, and the bytes of the picked one. */
static tui_rect sq_keys[3];
static char sq_do[3];
static unsigned sq_tall=1;
static void sq_foot(tui_surface *sf,tui_rect a,int i, int count, char what,const char *label,const char *value,uint8_t hue)
{
    sq_do[i]=what;
    sq_keys[i] = sq_footer_key(sf, a, i, count, label, value, hue, false);
}
static const char *sq_kind_of(unsigned sak)
{
    switch(sak){
    case 0x08: case 0x88: return "MIFARE CLASSIC 1K";
    case 0x18: return "MIFARE CLASSIC 4K";
    case 0x09: return "MIFARE MINI";
    case 0x00: return "ULTRALIGHT OR NTAG";
    case 0x20: case 0x28: return "ISO 14443-4 CARD";
    default: return "UNKNOWN KIND";
    }
}
static const char *sq_kind(void){return sq_kind_of(card.sak);}

/* The cards SAVE has put on the SD, newest first, for a board with no reader
   to show. Read once, as the page opens. */
#define SAVED_MAX 12
static EXT_RAM_BSS_ATTR struct { time_t at; char uid[32]; uint16_t blocks,read; uint8_t sak; } saved[SAVED_MAX];
static uint8_t nsaved;
static bool no_reader(void)
{
    ls_mixrf_status_t m;
    ls_mixrf_snapshot(&m);
    return (!m.nfc||!strncmp(card.status,"Connect NFC",11))&&!card.identified&&!card.busy;
}
static void saved_read(void)
{
    nsaved=0;
    DIR *d=opendir(NFC_DIR);
    if(!d)return;
    for(struct dirent *e;(e=readdir(d));){
        char path[320],text[200];
        struct stat st;
        if(strncmp(e->d_name,"card-",5))continue;
        snprintf(path,sizeof(path),NFC_DIR "/%s",e->d_name);
        FILE *f=fopen(path,"r");
        if(!f)continue;
        const size_t n=fread(text,1,sizeof(text)-1,f);
        fclose(f);
        text[n]=0;
        const time_t at=stat(path,&st)?0:st.st_mtime;
        const char *u=strstr(text,"UID: "),*s=strstr(text,"SAK: "),*b=strstr(text,"Blocks: "),*r=strstr(text,"Read: ");
        if(!u||!s||!b||!r)continue;
        int k=nsaved<SAVED_MAX?nsaved++:SAVED_MAX-1;
        if(k==SAVED_MAX-1&&nsaved==SAVED_MAX&&saved[k].uid[0]&&saved[k].at>at)continue;
        for(;k>0&&saved[k-1].at<at;k--)saved[k]=saved[k-1];
        saved[k].at=at;
        snprintf(saved[k].uid,sizeof(saved[k].uid),"%.*s",(int)strcspn(u+5,"\r\n"),u+5);
        saved[k].sak=(uint8_t)strtoul(s+5,NULL,16);
        saved[k].blocks=(uint16_t)atoi(b+8);
        saved[k].read=(uint16_t)atoi(r+6);
    }
    closedir(d);
}
static void draw_no_reader(tui_surface *sf,tui_rect a)
{
    char t[48],when[24];
    const tui_rect in=tui_rect_make(a.x+1,a.y,a.w-2,a.h);
    tui_put_str(sf,in,in.x+(in.w-13)/2,a.y+1,"NO NFC READER",SQ_BRIGHT(TUI_YELLOW));
    snprintf(t,sizeof(t),"%d",nsaved);
    sq_rule(sf,in,a.y+3,"SAVED CARDS",nsaved?t:"",TUI_CYAN);
    if(!nsaved){tui_put_str(sf,in,in.x+(in.w-22)/2,a.y+5,"none on the SD card yet",SQ_INK(TUI_WHITE));return;}
    const int end=a.y+a.h-4;
    for(int i=0;i<nsaved&&a.y+6+i*2<end;i++){
        const int y=a.y+5+i*2;
        tui_put_str(sf,in,in.x+2,y,saved[i].uid,SQ_BRIGHT(TUI_WHITE));
        const char *kind=sq_kind_of(saved[i].sak);
        tui_put_str(sf,in,in.x+in.w-1-(int)strlen(kind),y,kind,SQ_INK(TUI_CYAN));
        sq_date(when,sizeof(when),saved[i].at,true);
        tui_put_str(sf,in,in.x+2,y+1,when,LS_ATTR_DIM);
        const bool all=saved[i].blocks&&saved[i].read==saved[i].blocks;
        if(!saved[i].read)snprintf(t,sizeof(t),"number only");
        else snprintf(t,sizeof(t),"%u of %u blocks",saved[i].read,saved[i].blocks);
        tui_put_str(sf,in,in.x+in.w-1-(int)strlen(t),y+1,t,SQ_INK(all?TUI_GREEN:TUI_YELLOW));
    }
    snprintf(t,sizeof(t),"%d saved",nsaved);
    sq_foot(sf, a, 0, 1, 'f',"FILES",t,TUI_CYAN);
}
static void draw_square(tui_surface *sf,tui_rect a)
{
    static const struct { char c; uint8_t hue; const char *w; } ST[6]={{'.',0,"unread"},{'>',TUI_CYAN,"reading"},{'=',TUI_GREEN,"read"},{'x',TUI_YELLOW,"wrong key"},{'!',TUI_RED,"error"},{'-',TUI_MAGENTA,"refused"}};
    char t[96];
    const tui_rect in=tui_rect_make(a.x+1,a.y,a.w-2,a.h);
    const int keys=a.y+a.h-4;
    memset(sq_keys,0,sizeof(sq_keys));
    cells=(tui_rect){0};
    if(no_reader()){draw_no_reader(sf,a);return;}
    const ls_btn_t deck[]={{"SCAN","ID",'i',false,card.busy},{"KEY A","SET",'a',false,card.busy},{"KEY B","SET",'b',false,card.busy},{"MARK","NOTES",'j',false,!card.identified}};
    ls_btn_bar_raised(sf,tui_rect_make(a.x,a.y,a.w,0),deck,4,-1);
    if(card.busy){
        if(card.blocks)snprintf(t,sizeof(t),"%u of %u blocks read",card.read_blocks,card.blocks); else snprintf(t,sizeof(t),"no card on it yet");
        sq_foot(sf, a, 0, 1, 'x',"STOP",t,TUI_YELLOW);
    }else if(!card.identified){
        sq_foot(sf, a, 0, 2, 'r',"READ A CARD","all it holds",TUI_GREEN);
        sq_foot(sf, a, 1, 2, 'i',"SCAN","number only",TUI_CYAN);
    }else{
        sq_foot(sf, a, 0, 2, 'r',"READ",card.read_blocks?"again":"all it holds",TUI_GREEN);
        sq_foot(sf, a, 1, 2, 's',"SAVE","on the SD card",TUI_CYAN);
    }
    const char *say=feedback[0]?feedback:card.status;
    if(!card.identified){       /* the reader, and what it says */
        static const char *const ART[6]={"  .---------------.","  |  ))) (o) (((  |","  |  ))) (o) (((  |","  '---------------'","","" };
        for(int i=0;i<4;i++)tui_put_str(sf,in,in.x+(in.w-19)/2,a.y+6+i,ART[i],SQ_BRIGHT(card.busy?TUI_GREEN:TUI_CYAN));
        char l[2][64];
        const int k=ls_wrap_text(say,in.w-4,l[0],sizeof(l[0]),2);
        for(int i=0;i<k;i++)tui_put_str(sf,in,in.x+(in.w-(int)strlen(l[i]))/2,a.y+12+i,l[i],SQ_INK(TUI_WHITE));
        return;
    }
    int n=0;
    for(unsigned i=0;i<card.uid_len&&n<40;i++)n+=snprintf(t+n,sizeof(t)-n,"%02X ",card.uid[i]);
    tui_put_str(sf,in,in.x+2,a.y,t,SQ_BRIGHT(TUI_WHITE));
    tui_put_str(sf,in,in.x+2,a.y+1,sq_kind(),SQ_BRIGHT(TUI_CYAN));
    snprintf(t,sizeof(t),"ATQA %04X SAK %02X",card.atqa,card.sak);
    tui_put_str(sf,in,in.x+in.w-1-(int)strlen(t),a.y+1,t,LS_ATTR_DIM);
    snprintf(t,sizeof(t),"%.*s",in.w-3,say);
    const int lines=(card.blocks+15)/16;
    if(lines<=4)tui_put_str(sf,in,in.x+2,a.y+2,t,SQ_INK(card.errors?TUI_YELLOW:TUI_GREEN));
    if(!card.blocks)return;
    if(selected_block>=card.blocks)selected_block=0;

    sq_tall=lines<=4?2:1;
    cells=tui_rect_make(in.x+5,a.y+(lines<=4?4:2),38,lines*(int)sq_tall);
    unsigned seen[6]={0};
    for(unsigned b=0;b<card.blocks;b++){
        const unsigned v=card.block_state[b]<6?card.block_state[b]:0,c=b%16;
        const int x=cells.x+(int)(c*2+c/4),y=cells.y+(int)(b/16*sq_tall);
        seen[v]++;
        if(!c){snprintf(t,sizeof(t),"%3u",b);tui_put_str(sf,in,in.x+1,y,t,LS_ATTR_DIM);}
        const bool on=b==selected_block;
        const uint8_t at=on?SQ_BRIGHT(TUI_WHITE):ST[v].hue?SQ_BRIGHT(ST[v].hue):LS_ATTR_DIM;
        tui_put_char(sf,in,x,y,on?'[':ST[v].c,at);
        tui_put_char(sf,in,x+1,y,on?']':ST[v].c,at);
    }
    /* how many of each, in the colours of the map */
    int x=in.x+1;
    const int ky=cells.y+cells.h;
    for(int v=0;v<6;v++){
        if(!seen[v])continue;
        snprintf(t,sizeof(t),"%u %s",seen[v],ST[v].w);
        if(x+(int)strlen(t)>in.x+in.w)break;
        tui_put_str(sf,in,x,ky,t,ST[v].hue?SQ_INK(ST[v].hue):LS_ATTR_DIM);
        x+=(int)strlen(t)+2;
    }
    const unsigned sector=ls_classic_sector(selected_block),first=ls_classic_first(sector),count=ls_classic_count(sector);
    const int hy=ky+1+(keys-ky>8);
    if(hy+3>keys)return;
    snprintf(t,sizeof(t),"BLOCK %u, SECTOR %u%s",selected_block,sector,selected_block==first+count-1?", KEYS":selected_block==0?", MAKER":"");
    char k[24];
    snprintf(k,sizeof(k),"key A %s B %s",card.sector_keys[sector]&1?"ok":"?",card.sector_keys[sector]&2?"ok":"?");
    sq_rule(sf,in,hy,t,k,TUI_CYAN);
    uint8_t data[16]={0};uint16_t mask=0;ls_nfc_suite_block(selected_block,data,&mask);
    for(int r=0;r<2;r++)for(int c=0;c<8;c++){
        const int i=r*8+c;
        const bool ok=mask&(1u<<i);
        if(ok)snprintf(t,sizeof(t),"%02X",data[i]);else snprintf(t,sizeof(t),"..");
        tui_put_str(sf,in,in.x+2+c*3,hy+1+r,t,ok?SQ_BRIGHT(TUI_GREEN):LS_ATTR_DIM);
        tui_put_char(sf,in,in.x+30+c,hy+1+r,ok&&data[i]>=32&&data[i]<127?data[i]:'.',ok?SQ_BRIGHT(TUI_WHITE):LS_ATTR_DIM);
    }
    if(selected_block==first+count-1&&(mask&0x03c0)==0x03c0&&hy+3<keys){
        const unsigned c1=data[7]>>4,c2=data[8]&15,c3=data[8]>>4;
        const bool valid=((data[6]&15)^c1)==15&&((data[6]>>4)^c2)==15&&((data[7]&15)^c3)==15;
        snprintf(t,sizeof(t),"access bits %X %X %X %s",c1,c2,c3,valid?"agree":"do not agree");
        tui_put_str(sf,in,in.x+2,hy+3,t,SQ_INK(valid?TUI_YELLOW:TUI_RED));
    }
    /* the sectors that have opened, by key, in what is left */
    const int gy=hy+5;
    if(gy+3>keys)return;
    sq_rule(sf,in,gy,"KEYS THAT OPENED A SECTOR",NULL,TUI_YELLOW);
    for(int r=0;r<2;r++){
        tui_put_char(sf,in,in.x+2,gy+1+r,r?'B':'A',SQ_INK(TUI_YELLOW));
        for(unsigned i=0;i<card.sectors&&i<40;i++){
            const bool ok=card.sector_keys[i]&(1<<r);
            tui_put_char(sf,in,in.x+4+(int)(card.sectors<=16?i*2:i),gy+1+r,ok?'#':'.',ok?SQ_BRIGHT(TUI_GREEN):LS_ATTR_DIM);
        }
    }
}
static bool sq_touch(int col,int row)
{
    static const char DO[]="irxvabsj",DECK[]="iabj";
    const int b=ls_btn_hit(col,row);
    char what=b>=0&&b<4?DECK[b]:0;
    for(int i=0;i<3&&!what;i++)if(tui_rect_contains(sq_keys[i],col,row))what=sq_do[i];
    if(what=='f'){ls_app_open_id("files");return true;}
    if(what){action((int)(strchr(DO,what)-DO));return true;}
    if(tui_rect_contains(cells,col,row)){
        const int x=col-cells.x,c=x/9*4+(x%9>7?7:x%9)/2;
        const unsigned at=(unsigned)((row-cells.y)/(int)sq_tall*16+(c>15?15:c));
        if(at<card.blocks)selected_block=at;
    }
    return true;
}
static bool swipe(int dx,int dy,int col,int row)
{
    (void)dy;(void)col;(void)row;
    if(!dx||!card.blocks)return false;
    selected_block=(selected_block+(dx<0?1:card.blocks-1))%card.blocks;
    return true;
}

static void draw(tui_surface *sf,tui_rect a){
 if(ls_tui_is_square()){ls_nfc_suite_snapshot(&card);draw_square(sf,a);return;}
 ls_nfc_suite_snapshot(&card);if(card.blocks && selected_block>=card.blocks)selected_block=0;
 int64_t now=esp_timer_get_time();
 for(unsigned b=0;b<card.blocks;b++)if(previous_state[b]!=card.block_state[b]){previous_state[b]=card.block_state[b];block_changed[b]=now;}
 portrait=a.w<90;
 back=tui_rect_make(a.x,a.y+a.h-1,6,1);
 /* Landscape gets the PREV / NEXT / BACK keys too: BACK was a one-row
    [BACK] tag in the hint line there. */
 if(!portrait || a.h>35){
  back.w=0;
  ls_btn_t nav[]={{"PREV","PAGE",',',false,!card.blocks||selected_block<page_size},{"NEXT","PAGE",'.',false,!card.blocks||page_first+page_size>=card.blocks},{"BACK","RADIOS",0,false,false}};
  int nav_h=portrait?5:4;
  ls_btn_bar_raised_slot(sf,tui_rect_make(a.x,a.y+a.h-nav_h,a.w,nav_h),nav,3,-1,LS_BTN_SLOT_WATERFALL);
  a.h-=nav_h;
 }
 ls_btn_t buttons[]={{"SCAN","ID",'i',false,card.busy},{"READ","A + B",'r',card.reading,card.busy},{"STOP","KEEP",'x',false,!card.busy},{"VIEW",detail?"HEX":"MAP",'v',detail,false},{"KEY A","SET",'a',false,card.busy},{"KEY B","SET",'b',false,card.busy},{"SAVE","SD",'s',false,card.busy||!card.identified},{"MARK","JOURNAL",'j',false,!card.identified}};
 int h=ls_btn_raised_height(a,8);ls_btn_bar_raised(sf,tui_rect_make(a.x,a.y,a.w,h),buttons,8,focus);
 tui_rect box=tui_rect_make(a.x,a.y+h,a.w,a.h-h-2);ls_panel_box(sf,box,LS_TEXT(t_scr_nfc_card_workbench, "CARD WORKBENCH"),TUI_CYAN);
 ls_motion_busy(sf,box,card.busy);
 char line[112],uid[32]={0};for(unsigned n=0;n<card.uid_len;n++)snprintf(uid+n*2,sizeof(uid)-n*2,"%02X",card.uid[n]);
 LS_SNPRINTF(t_scr_nfc_uid_s_atqa_04x, line,sizeof(line),"UID %s  ATQA %04X  SAK %02X",card.identified?uid:"--",card.atqa,card.sak);tui_put_str(sf,box,box.x+2,box.y+1,card.identified?line:"UID --  ATQA --  SAK --",LS_ATTR_DIM);
 snprintf(line,sizeof(line),portrait?"%u/%u read | auth %lu/%lu | E%lu N%lu":"%u/%u blocks read | %lu auth OK / %lu attempts | %lu errors / %lu NAKs",card.read_blocks,card.blocks,(unsigned long)card.auth_ok,(unsigned long)card.attempts,(unsigned long)card.errors,(unsigned long)card.naks);tui_put_str(sf,box,box.x+2,box.y+2,line,LS_ATTR_DIM);
 if(!card.identified){tui_put_str(sf,box,box.x+2,box.y+4,LS_TEXT(t_scr_nfc_scan_verifies_the_uid, "SCAN verifies the UID and memory layout."),LS_ATTR_DIM);tui_put_str(sf,box,box.x+2,box.y+6,LS_TEXT(t_scr_nfc_read_uses_key_a, "READ uses Key A/B. Default: FFFFFFFFFFFF."),LS_ATTR_DIM);tui_put_str(sf,box,box.x+2,box.y+8,ls_fit(box.w-4,LS_TEXT(t_scr_nfc_set_your_keys_with, "Set your keys with KEY A/B. Colours are live."),"Set your keys with KEY A and KEY B."),LS_ATTR_DIM);}
 else if(!card.blocks)tui_put_str(sf,box,box.x+2,box.y+4,LS_TEXT(t_scr_nfc_identity_verified_memory_protocol, "Identity verified. Memory protocol unsupported; no blocks invented."),LS_ATTR_DIM);
 else {
  unsigned sector=ls_classic_sector(selected_block),first=ls_classic_first(sector),count=ls_classic_count(sector);
  LS_SNPRINTF(t_scr_nfc_block_03u_sector_02u, line,sizeof(line),"Block %03u / sector %02u / %s | Key A %s  B %s",selected_block,sector,selected_block==first+count-1?"TRAILER":selected_block==0?"MANUFACTURER":"DATA",card.sector_keys[sector]&1?"verified":"unverified",card.sector_keys[sector]&2?"verified":"unverified");if(portrait)LS_SNPRINTF(t_scr_nfc_b_03u_s_02u, line,sizeof(line),"B%03u S%02u %s | A:%s B:%s",selected_block,sector,selected_block==first+count-1?"TRAILER":selected_block==0?"MFR":"DATA",card.sector_keys[sector]&1?"OK":"?",card.sector_keys[sector]&2?"OK":"?");tui_put_str(sf,box,box.x+2,box.y+3,line,LS_ATTR_DIM);
  if(detail){
   uint8_t data[16]={0};uint16_t mask=0;ls_nfc_suite_block(selected_block,data,&mask);
   for(unsigned row=0;row<2;row++){
    char hex[64],ascii[9];int pos=snprintf(hex,sizeof(hex),"%02X: ",row*8);
    for(unsigned col=0;col<8;col++){unsigned b=row*8+col;bool valid=mask&(1u<<b);pos+=snprintf(hex+pos,sizeof(hex)-pos,valid?"%02X ":"?? ",data[b]);ascii[col]=valid?(data[b]>=32&&data[b]<127?data[b]:'.'):'?';}ascii[8]=0;
    snprintf(line,sizeof(line),"%s  |%s|",hex,ascii);tui_put_str(sf,box,box.x+2,box.y+6+row*2,line,TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
   }
   tui_put_str(sf,box,box.x+2,box.y+11,LS_TEXT(t_scr_nfc_unread_or_non_readable, "?? = unread or non-readable bytes"),LS_ATTR_DIM);
   if(selected_block==first+count-1 && (mask&0x03c0)==0x03c0){
    unsigned c1=data[7]>>4,c2=data[8]&15,c3=data[8]>>4;
    bool valid=((data[6]&15)^c1)==15 && ((data[6]>>4)^c2)==15 && ((data[7]&15)^c3)==15;
    snprintf(line,sizeof(line),portrait?"Access %s | C1/2/3 %X/%X/%X | GPB %02X":"Access bits: %s | groups C1/C2/C3 %X/%X/%X | GPB %02X",valid?(portrait?"OK":"redundancy OK"):"INVALID",c1,c2,c3,data[9]);tui_put_str(sf,box,box.x+2,box.y+13,line,LS_ATTR_DIM);
   }
  }else{
   cells=tui_rect_make(box.x+2,box.y+5,box.w-4,box.h-7);cell_width=portrait?6:5;cell_height=portrait?3:1;columns=cells.w/cell_width;if(columns>(portrait?8u:16u))columns=portrait?8:16;if(!columns)columns=1;
   unsigned rows=cells.h>(int)cell_height?cells.h/cell_height:1,capacity=columns*rows;page_size=capacity;page_first=selected_block/capacity*capacity;
   if(!portrait && card.blocks>page_first){              /* one row a line of blocks: a held finger slides over them */
    const unsigned here=card.blocks-page_first<capacity?card.blocks-page_first:capacity;
    const int lines=(here+columns-1)/columns;int top=0,at=(selected_block-page_first)/columns,sc,sr,c,y;
    if(ls_slide_view(&slide,tui_rect_make(cells.x,cells.y,columns*cell_width,lines),1,&top,lines,lines,&at)&&ls_tui_touch_held(&sc,&sr,&c,&y)){
     c=c<cells.x?0:(c-cells.x)/(int)cell_width;if(c>=(int)columns)c=columns-1;
     selected_block=page_first+at*columns+c;if(selected_block>=card.blocks)selected_block=card.blocks-1;focus=-1;
    }
   }
   for(unsigned n=0;n<capacity && page_first+n<card.blocks;n++){
    unsigned b=page_first+n,v=card.block_state[b];char text[6];snprintf(text,sizeof(text),b==selected_block?">%02X<":"[%02X]",b);
    uint8_t color=v==LS_CARD_READ?TUI_GREEN:v==LS_CARD_ACTIVE?TUI_CYAN:v==LS_CARD_AUTH_FAILED?TUI_YELLOW:v==LS_CARD_ERROR?TUI_RED:v==LS_CARD_NAK?TUI_MAGENTA:TUI_WHITE;
    if(v==LS_CARD_READ && block_changed[b] && now-block_changed[b]<350000)color=TUI_WHITE|TUI_BRIGHT;
    int x=cells.x+(n%columns)*cell_width,y=cells.y+(n/columns)*cell_height;
    if(portrait)ls_fill_dither(sf,tui_rect_make(x,y,cell_width-1,cell_height-1),LS_DITHER_LIGHT,color);
    if(v==LS_CARD_ACTIVE)text[0]=ls_motion_pip(card.busy);
    tui_put_str(sf,cells,x,y+(portrait?1:0),text,ls_ink_hue(TUI_ATTR(color|(b==selected_block?TUI_BRIGHT:0),TUI_BLACK)));
   }
   if(box.w>=110){
    tui_rect preview=tui_rect_make(box.x+84,box.y+5,box.w-86,box.h-8);
    ls_panel_box(sf,preview,"SELECTED BLOCK",TUI_CYAN);
    uint8_t data[16]={0};uint16_t mask=0;ls_nfc_suite_block(selected_block,data,&mask);
    snprintf(line,sizeof(line),"%03u / sector %02u",selected_block,sector);
    tui_put_str(sf,preview,preview.x+2,preview.y+1,line,LS_ATTR_DIM);
    for(unsigned row=0;row<4;row++){
     char text[40],ascii[5];int pos=snprintf(text,sizeof(text),"%02X ",row*4);
     for(unsigned col=0;col<4;col++){unsigned b=row*4+col;bool valid=mask&(1u<<b);pos+=snprintf(text+pos,sizeof(text)-pos,valid?"%02X ":"?? ",data[b]);ascii[col]=valid?(data[b]>=32&&data[b]<127?data[b]:'.'):'?';}ascii[4]=0;
     snprintf(line,sizeof(line),"%s %s",text,ascii);
     tui_put_str(sf,preview,preview.x+2,preview.y+2+row,line,LS_ATTR_DIM);
    }
    tui_put_str(sf,preview,preview.x+2,preview.y+7,mask?"Parity + CRC verified":"No verified bytes",LS_ATTR_DIM);
    tui_put_str(sf,preview,preview.x+2,preview.y+8,"?? = unknown bytes",LS_ATTR_DIM);
   }
  }
 }
 tui_put_str(sf,box,box.x+2,box.y+box.h-2,portrait?ls_fit(box.w-4,"Grey ? / Green read / Yellow auth / Red error","Green read  Yellow auth  Red error"):"Grey unread / cyan active / green read / yellow auth failed / red error / purple NAK",LS_ATTR_DIM);
 if(card.blocks && !detail){
  int width=box.w-4;if(width>40)width=40;
  for(int x=0;x<width;x++)tui_put_char(sf,box,box.x+2+x,box.y+4,x*card.blocks<card.read_blocks*width?'=':'.',ls_ink_hue(TUI_ATTR(TUI_GREEN,TUI_BLACK)));
 }
 snprintf(line,sizeof(line),"%c %s",ls_motion_pip(card.busy),feedback[0]?feedback:card.status);
 ls_safe_line(sf,a,a.y+a.h-2,line,LS_ATTR_DIM);
 ls_safe_line(sf,a,a.y+a.h-1,!ls_tui_keys_shown()?"Purple NAK | tap block / VIEW for bytes":back.w?"[BACK] Arrows: blocks | Enter: hex | Tab: controls":portrait?"Purple NAK | tap block / VIEW for bytes":"Arrows: blocks | Enter: hex | Tab: controls | Esc: receive history",LS_ATTR_DIM);

}
static bool key(ls_tk_t k,char c){
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
 if(k==LS_TK_TAB){ls_btn_navigate(k,&slot,&focus,false);return true;}
 if(k==LS_TK_ENTER){if(focus>=0){if(ls_btn_enabled(0,focus))action(focus);}else detail=!detail;return true;}
 if(k==LS_TK_UP||k==LS_TK_DOWN||k==LS_TK_LEFT||k==LS_TK_RIGHT){focus=-1;int delta=k==LS_TK_LEFT?-1:k==LS_TK_RIGHT?1:k==LS_TK_UP?-(int)(columns?columns:16):(int)(columns?columns:16);int n=(int)selected_block+delta;if(n>=0&&n<card.blocks)selected_block=n;return true;}
 if(k!=LS_TK_CHAR)return false;
 if(c==','){page_move(-1);return true;}if(c=='.'){page_move(1);return true;}
 const char *p=c?strchr("irxvabsj",c):NULL;if(!p)return false;action(p-"irxvabsj");return true;
}
static bool touch(int x,int y){if(ls_tui_is_square())return sq_touch(x,y);if(back.w && x>=back.x && x<back.x+back.w && y==back.y)return false;int i=ls_btn_hit(x,y);if(i>=0){action(i);return true;}if(!back.w){i=ls_btn_hit_slot(x,y,LS_BTN_SLOT_WATERFALL);if(i==2)return false;if(i>=0){page_move(i?1:-1);return true;}}if(!detail && !ls_slide_pick_tap_is_lift(&slide) && x>=cells.x && y>=cells.y && x<cells.x+(int)(columns*cell_width) && y<cells.y+(int)(page_size/columns*cell_height)){unsigned b=page_first+(y-cells.y)/cell_height*columns+(x-cells.x)/cell_width;if(b<card.blocks){selected_block=b;focus=-1;}}return true;}
const ls_tui_screen_t ls_scr_nfc={.name="NFC",.enter=enter,.draw=draw,.key=key,.touch=touch,.swipe=swipe};
