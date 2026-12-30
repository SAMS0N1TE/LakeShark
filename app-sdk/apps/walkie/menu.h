/* SPDX-License-Identifier: GPL-3.0-only
 * The settings, on the sheet that a swipe up brings: four pages, and [-] and
 * [+] where a setting goes up and down. The sheet stays open under taps. */
/* ---- the settings that go up and down ---------------------------------- */
static int clamp(int v,int lo,int hi) { return v<lo?lo:v>hi?hi:v; }
static bool stepped(int id) {
    switch(id) {
    case A_CHAN:case A_PLAN:case A_STEP:case A_CODE:case A_GAIN:case A_POWER:case A_DELAY:return true;
    case A_SQL:return st.mode==FM;
    default:return false;
    }
}
static void bump(int id,int d) {
    notice=NULL;
    switch(id) {
    case A_CHAN:step_channel(d);break;
    case A_PLAN:pick_plan((L.plan[bank]+d+PLANS)%PLANS);break;
    case A_STEP:pick_step(clamp(L.step[bank]+d,0,STEPS-1));break;
    case A_CODE:
        if(st.mode==FM) pick_tone(clamp(L.tone[bank]+d,0,STAR_CTCSS_TONES));
        else if(st.mode==P25) {st.nac=(st.nac+d)&0xfff;rx_filter();}
        else if(dmr) pick_cc((st.cc+d)&15);
        else pick_group(clamp(st.group+d,1,255));
        break;
    case A_SQL:pick_sql(clamp(st.sql+d,0,9));break;
    case A_GAIN:pick_gain(clamp((watch_gain==LAP_GAIN_AUTO?0:watch_gain/50)+d,0,9));break;
    case A_POWER: {
        int i=0;
        while(i<(int)sizeof powers-1 && powers[i]<st.dbm) i++;
        pick_power(clamp(i+d,0,(int)sizeof powers-1));
        break;
    }
    case A_DELAY:pick_delay(clamp(tx_delay()/100+d,0,8));break;
    }
}
/* ---- the sheet ----------------------------------------------------------- */
#define SHEET_ROWS 3
static int menu_tab;
static struct { int8_t item,way; } sheet_at[LAP_SHEET_MAX];   /* what each key after the pages does */
static int sheet_n;
typedef struct { lap_btn_t keys[LAP_SHEET_MAX]; uint8_t hues[LAP_SHEET_MAX],spans[LAP_SHEET_MAX]; int n; } sheet_t;
static void sheet_put(sheet_t *s,int i,int way,int span) {
    const item_t *t=items+i;
    if(s->n>=LAP_SHEET_MAX) return;
    s->keys[s->n]=(lap_btn_t){.label=way<0?"[-]":way>0?"[+]":t->name,.value=way?NULL:t->value,.on=!way && t->on};
    s->hues[s->n]=t->idle?LAP_WHITE:t->hue;s->spans[s->n]=span;
    sheet_at[s->n].item=i;sheet_at[s->n].way=way;
    s->n++;
}
/* The settings that step come first, two to a row, and the other keys share
 * the rows that are left, so every page is as tall as the next. */
static void sheet_keys(void) {
    static const char *const names[]={"TUNE","HEAR","SEND","VIEW"};
    static const uint8_t tints[]={LAP_CYAN,LAP_GREEN,LAP_RED,LAP_YELLOW};
    sheet_n=0;
    if(menu_blocked() || lap_millis()-mix_at<400) return;     /* no keys: the sheet goes down and shows the sliders */
    sheet_t s={0};
    for(;s.n<DRAWERS;s.n++) {
        s.keys[s.n]=(lap_btn_t){.label=names[s.n],.on=s.n==menu_tab};
        s.hues[s.n]=tints[s.n];s.spans[s.n]=6;
    }
    fill_drawer(menu_tab);
    int plain[sizeof items/sizeof *items],m=0,halves=0;
    for(int i=0;i<item_n;i++) {
        if(!stepped(items[i].id)) {plain[m++]=i;continue;}
        sheet_put(&s,i,-1,3);sheet_put(&s,i,0,6);sheet_put(&s,i,1,3);
        halves++;
    }
    int k=0;
    if(halves&1 && m) {sheet_put(&s,plain[k++],0,12);halves++;}
    for(int rows=SHEET_ROWS-halves/2;k<m;rows--) {
        const int left=m-k,row=rows<2?left:(left+rows-1)/rows,fit=row>4?4:row;
        for(int i=0;i<fit;i++) sheet_put(&s,plain[k++],0,24/fit);
    }
    sheet_n=s.n;
    lap_ui_sheet(s.keys,s.hues,s.spans,s.n);
}
static bool sheet_touch(int x,int y) {
    if(y<lap_rows()) return false;
    const int k=lap_ui_key_hit(x,y);
    if(k<0 || k>=sheet_n) return false;
    if(k<DRAWERS) {menu_tab=k;return true;}
    fill_drawer(menu_tab);
    const int i=sheet_at[k].item,way=sheet_at[k].way;
    if(i>=item_n) return true;
    if(way) bump(items[i].id,way);
    else act(items[i].id);
    return true;
}
/* ---- the same pages in the deck, for a keyboard -------------------------- */
static int picked;                      /* the row in hand, from 1 */
/* A number or up and down pick a setting, left and right change it, ENTER opens it. */
static bool drawer_key(lap_key_t k,char ch) {
    fill_drawer(drawer);
    const item_t *it=picked && picked<=item_n?items+picked-1:NULL;
    switch(k) {
    case LAP_KEY_UP:picked=picked>1?picked-1:item_n;return true;
    case LAP_KEY_DOWN:picked=picked%item_n+1;return true;
    case LAP_KEY_LEFT:case LAP_KEY_RIGHT:
        if(it && stepped(it->id)) bump(it->id,k==LAP_KEY_LEFT?-1:1);
        return true;
    case LAP_KEY_ENTER:if(it) act(it->id);return true;
    case LAP_KEY_CHAR:
        if(ch<'1' || ch>'9') return false;
        if(ch-'0'>item_n) return true;
        picked=ch-'0';
        if(!stepped(items[picked-1].id)) act(items[picked-1].id);
        return true;
    default:return false;
    }
}
