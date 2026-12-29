/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cell_book.h"
#include "ls_textpack.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NEAR_M 1000                 /* the same place, for what should not change there */
#define REACH_M 5000                /* as far as one cell is heard: beyond it the same PCI is another's */
#define HERE_M 300
#define SAME_STAY_S 43200           /* without a fix, the same place for this long */
#define TWICE_S 600
#define SETTLED_LOOKS 4             /* a channel is known after this many captures */
#define NEWCOMER_DB 150             /* tenths */

void cell_book_init(cell_book_t *b,cell_entry_t *room,unsigned max)
{
    memset(b,0,sizeof(*b));b->cell=room;b->max=max;
}
void cell_book_samples(cell_book_t *b,cell_sample_t *room,unsigned max){b->sample=room;b->sample_max=room?max:0;b->samples=b->sample_at=0;}
static void sample(cell_book_t *b,uint16_t id,uint32_t uptime_s,int16_t level10)
{
    if(!b->sample_max)return;
    b->sample[b->sample_at]=(cell_sample_t){.uptime_s=uptime_s,.id=id,.level10=level10};
    b->sample_at=(b->sample_at+1)%b->sample_max;
    if(b->samples<b->sample_max)b->samples++;
}
unsigned cell_book_levels(const cell_book_t *b,uint16_t id,cell_sample_t *out,unsigned max)
{
    unsigned n=0;
    for(unsigned k=0;k<b->samples && n<max;k++) {
        const cell_sample_t *s=&b->sample[(b->sample_at+b->sample_max-1-k)%b->sample_max];
        if(s->id==id)out[n++]=*s;
    }
    for(unsigned i=0;i<n/2;i++){cell_sample_t t=out[i];out[i]=out[n-1-i];out[n-1-i]=t;}
    return n;
}
static uint16_t new_id(cell_book_t *b){if(!++b->next_id)b->next_id=1;return b->next_id;}
bool cell_entry_sure(const cell_entry_t *e){return e->n_rb || e->named || e->looks>1 || (e->sources&CELL_BY_C6);}

/* Metres between two fixes, good to a percent over a few miles. */
static float metres(int32_t lat_a,int32_t lon_a,int32_t lat_b,int32_t lon_b)
{
    float y=(float)(lat_a-lat_b)*.11132f;
    float x=(float)(lon_a-lon_b)*.11132f*cosf((float)lat_a*1.745329e-8f);
    return sqrtf(x*x+y*y);
}
static bool within(const cell_entry_t *e,const cell_place_t *at,float range)
{
    if(e->fix && at->fix)return metres(e->lat6,e->lon6,at->lat6,at->lon6)<=range;
    /* No fix to compare: the same stay, as long as the board has been on. */
    return e->fix==at->fix && e->heard && at->uptime_s-e->heard<SAME_STAY_S;
}
static bool same_net(const lte_plmn_t *a,const lte_plmn_t *b){return a->mcc==b->mcc && a->mnc==b->mnc;}
static bool same_nets(const cell_entry_t *e,const lte_sib1_t *s)
{
    if(e->plmns!=s->plmns)return false;
    for(int i=0;i<s->plmns;i++)if(!same_net(&e->plmn[i],&s->plmn[i]))return false;
    return true;
}
/* The entry for a cell heard at `at`: by its own number when it gave one, by
 * channel and PCI otherwise. *before gets a cell of another number that had
 * this channel and PCI here. */
static int find(const cell_book_t *b,const cell_place_t *at,const cell_heard_t *h,int *before)
{
    int plain=-1,newest=-1;
    *before=-1;
    for(unsigned i=0;i<b->n;i++) {
        const cell_entry_t *e=&b->cell[i];
        if(e->hz!=at->hz || e->pci!=h->pci || e->tdd!=h->tdd || ((e->sources^at->source)&CELL_BY_NR))continue;
        if(h->sib1 && e->named && e->eci==h->sib1->cell_id)return (int)i;
        if(!within(e,at,h->sib1 && e->named?NEAR_M:REACH_M)) {
            /* One PCI serves many masts; without a number a far one is another. */
            if(!e->named && !h->sib1 && !(e->fix && at->fix) && !e->heard)plain=(int)i;
            continue;
        }
        if(!e->named)plain=(int)i;
        else if(newest<0 || e->last>=b->cell[newest].last)newest=(int)i;
    }
    if(h->sib1){*before=newest;return plain;}
    return newest>=0?newest:plain;
}
static int room(cell_book_t *b)
{
    if(b->n<b->max)return (int)b->n++;
    /* Full: the one heard longest ago goes, nameless ones first. */
    int worst=0;
    for(unsigned i=1;i<b->n;i++) {
        const cell_entry_t *e=&b->cell[i],*w=&b->cell[worst];
        if(e->named!=w->named?!e->named:e->last<w->last)worst=(int)i;
    }
    return worst;
}
static void raise(cell_entry_t *e,unsigned bit,const cell_place_t *at){e->why|=(uint8_t)bit;e->why_at=at->unix_s;}

static void name_it(cell_book_t *b,int index,int before,const cell_place_t *at,const lte_sib1_t *s)
{
    cell_entry_t *e=&b->cell[index];
    if(e->named) {
        if(!same_nets(e,s)){e->was_net=e->plmn[0];raise(e,CELL_WHY_OPERATOR,at);}
        if(e->tac!=s->tac){e->was_tac=e->tac;raise(e,CELL_WHY_AREA,at);}
    } else if(before>=0) {
        const cell_entry_t *old=&b->cell[before];
        e->was_eci=old->eci;raise(e,CELL_WHY_NUMBER,at);
        if(!same_net(&old->plmn[0],&s->plmn[0])){e->was_net=old->plmn[0];raise(e,CELL_WHY_OPERATOR,at);}
    }
    e->named=true;e->eci=s->cell_id;e->tac=s->tac;e->barred=s->barred;e->band=(uint8_t)s->band;
    e->plmns=(uint8_t)s->plmns;memcpy(e->plmn,s->plmn,sizeof(e->plmn));
    for(int i=0;i<s->plmns;i++)if(cell_operator_unknown(&s->plmn[i]))raise(e,CELL_WHY_UNKNOWN,at);
    /* A cell's number belongs to one transmitter. */
    for(unsigned i=0;i<b->n;i++) {
        cell_entry_t *o=&b->cell[i];
        if((int)i==index || !o->named || o->eci!=e->eci || !same_net(&o->plmn[0],&e->plmn[0]))continue;
        if((o->hz==e->hz && o->pci==e->pci) || !o->heard || at->uptime_s-o->heard>TWICE_S)continue;
        e->twin_hz=o->hz;e->twin_pci=o->pci;raise(e,CELL_WHY_TWICE,at);
        o->twin_hz=e->hz;o->twin_pci=e->pci;raise(o,CELL_WHY_TWICE,at);
    }
}
/* A cell heard before its number was read may have been a known one all along:
 * its nameless entry goes into that one. */
static void merge(cell_book_t *b,const cell_place_t *at,int *index,unsigned done)
{
    const int keep=index[done];
    for(unsigned i=0;i<b->n;i++) {
        const cell_entry_t *e=&b->cell[i];
        if((int)i==keep || (e->sources&CELL_BY_NR) || e->named || e->hz!=at->hz ||
           e->pci!=b->cell[keep].pci || e->tdd!=b->cell[keep].tdd || !within(e,at,REACH_M))continue;
        cell_entry_t *k=&b->cell[keep];
        for(unsigned s=0;s<b->samples;s++)if(b->sample[s].id==e->id)b->sample[s].id=k->id;
        k->looks=(uint16_t)(k->looks+e->looks>60000?60000:k->looks+e->looks);
        k->sources|=e->sources;
        if(at->identity_only && e->level10!=CELL_LEVEL_NONE)k->level10=e->level10;
        if(e->best10>k->best10 || (e->fix && !k->fix)){
            if(e->best10>k->best10)k->best10=e->best10;
            if(e->fix){k->fix=true;k->lat6=e->lat6;k->lon6=e->lon6;}
        }
        const unsigned last=--b->n;
        if(i!=last) {
            b->cell[i]=b->cell[last];
            for(unsigned j=0;j<=done;j++)if(index[j]==(int)last)index[j]=(int)i;
        }
        return;
    }
}
static cell_channel_t *channel_at(cell_book_t *b,const cell_place_t *at)
{
    cell_channel_t *c=NULL,*oldest=&b->channel[0];
    for(unsigned i=0;i<b->channels;i++) {
        if(b->channel[i].hz==at->hz)c=&b->channel[i];
        if(b->channel[i].uptime_s<oldest->uptime_s)oldest=&b->channel[i];
    }
    if(!c){c=b->channels<CELL_BOOK_CHANNELS?&b->channel[b->channels++]:oldest;memset(c,0,sizeof(*c));}
    bool moved=c->fix!=at->fix || (at->fix && metres(c->lat6,c->lon6,at->lat6,at->lon6)>HERE_M) ||
        at->uptime_s-c->uptime_s>SAME_STAY_S;
    if(!c->looks || moved) {
        memset(c,0,sizeof(*c));c->hz=at->hz;c->fix=at->fix;c->lat6=at->lat6;c->lon6=at->lon6;
    }
    c->uptime_s=at->uptime_s;
    return c;
}
static int usual_at(const cell_channel_t *c,uint16_t pci)
{
    for(int i=0;i<c->usuals;i++)if(c->usual[i]==pci)return i;
    return -1;
}
/* Compares this capture with what the channel held here before. */
static void compare(cell_book_t *b,cell_channel_t *c,const cell_place_t *at,const cell_heard_t *heard,unsigned n,const int *index)
{
    if(c->looks>=SETTLED_LOOKS && c->usuals && n) {
        int top=-1,next=CELL_LEVEL_NONE;
        for(unsigned i=0;i<n;i++)if(heard[i].level10!=CELL_LEVEL_NONE && (top<0 || heard[i].level10>heard[top].level10))top=(int)i;
        for(unsigned i=0;top>=0 && i<n;i++)if((int)i!=top && heard[i].level10>next)next=heard[i].level10;
        /* Measured against the usual cells' own level too: with one of them
         * missing, the capture alone would make any newcomer look strong. */
        for(unsigned i=0;i<b->n;i++) {
            const cell_entry_t *e=&b->cell[i];
            if(e->hz==c->hz && usual_at(c,e->pci)>=0 && e->heard && e->level10>next)next=e->level10;
        }
        if(top>=0 && index[top]>=0 && usual_at(c,heard[top].pci)<0 && b->cell[index[top]].looks==1 &&
           next!=CELL_LEVEL_NONE && heard[top].level10-next>=NEWCOMER_DB) {
            cell_entry_t *e=&b->cell[index[top]];
            e->over_db=(int16_t)((heard[top].level10-next)/10);raise(e,CELL_WHY_NEWCOMER,at);
        }
    }
    bool strangers=false,any=!c->usuals;int gone=0;
    for(unsigned i=0;i<n;i++)if(usual_at(c,heard[i].pci)<0)strangers=true;
    for(int k=0;k<c->usuals;k++) {
        bool here=false;
        for(unsigned i=0;i<n;i++)here|=heard[i].pci==c->usual[k];
        any|=here;
        c->missed[k]=here?0:(uint8_t)(c->missed[k]<250?c->missed[k]+1:250);
        gone+=c->missed[k]>=3;
    }
    if(strangers && c->usuals && gone==c->usuals) {
        if(c->looks>=SETTLED_LOOKS && c->usuals>=2)
            for(unsigned i=0;i<n;i++)if(index[i]>=0)raise(&b->cell[index[i]],CELL_WHY_NEIGHBOURS,at);
        c->usuals=0;c->looks=0;any=true;        /* the new ones are the usual ones now */
    }
    for(unsigned i=0;any && i<n;i++)
        if(usual_at(c,heard[i].pci)<0 && index[i]>=0 && b->cell[index[i]].looks>1 && c->usuals<4) {
            c->usual[c->usuals]=heard[i].pci;c->missed[c->usuals++]=0;
        }
    if(c->looks<60000)c->looks++;
}
unsigned cell_book_look(cell_book_t *b,const cell_place_t *at,const cell_heard_t *heard,unsigned n,int *where)
{
    int index[8];unsigned added=0;
    if(!b->max)return 0;
    if(n>8)n=8;
    for(unsigned i=0;i<n;i++) {
        const cell_heard_t *h=&heard[i];
        int before,at_index=find(b,at,h,&before);
        if(at_index<0) {
            at_index=room(b);
            b->cell[at_index]=(cell_entry_t){.hz=at->hz,.pci=h->pci,.id=new_id(b),.tdd=h->tdd,.first=at->unix_s,
                .level10=CELL_LEVEL_NONE,.best10=CELL_LEVEL_NONE};
            added++;b->noted++;
        }
        cell_entry_t *e=&b->cell[at_index];
        index[i]=at_index;
        if(e->looks<60000)e->looks++;
        e->sources|=at->source;
        if(at->source&CELL_BY_NR){
            e->nr_sfn=h->nr_sfn;e->nr_mib=h->nr_mib;e->nr_beam=h->nr_beam;
            e->nr_scs=h->nr_scs;e->barred=h->nr_barred;
        }
        if(at->unix_s){e->last=at->unix_s;if(!e->first)e->first=at->unix_s;}
        e->heard=at->uptime_s?at->uptime_s:1;
        /* A message seen once counts when it says what the last one said. */
        if(h->n_rb && (h->mib_sure || h->sib1)){e->n_rb=h->n_rb;e->ports=h->ports;}
        if(h->level10!=CELL_LEVEL_NONE) {
            e->level10=h->level10;
            sample(b,e->id,at->uptime_s,h->level10);
            bool best=e->best10==CELL_LEVEL_NONE || h->level10>e->best10;
            if(best)e->best10=h->level10;
            if(at->fix && (best || !e->fix)){e->fix=true;e->lat6=at->lat6;e->lon6=at->lon6;}
        }
        if((at->identity_only || (at->source&CELL_BY_C6)) && at->fix && !e->fix){e->fix=true;e->lat6=at->lat6;e->lon6=at->lon6;}
        if(h->sib1) {
            name_it(b,at_index,before==at_index?-1:before,at,h->sib1);
            merge(b,at,index,i);
        }
    }
    if(n && !at->identity_only && !(at->source&CELL_BY_C6))compare(b,channel_at(b,at),at,heard,n,index);
    if(where)for(unsigned i=0;i<n;i++)where[i]=index[i];
    if(n)b->revision++;
    return added;
}

unsigned cell_book_country(const cell_book_t *b,bool heard)
{
    struct { unsigned mcc,n; } c[8]={{0,0}};
    unsigned best=0;
    for(unsigned i=0;i<b->n;i++) {
        const cell_entry_t *e=&b->cell[i];
        if(!e->named || !e->plmns || (heard && !e->heard) || e->plmn[0].mcc<200 || e->plmn[0].mcc>=800)continue;
        unsigned k=0;
        while(k<8 && c[k].n && c[k].mcc!=e->plmn[0].mcc)k++;
        if(k==8)continue;
        c[k].mcc=e->plmn[0].mcc;
        if(++c[k].n>c[best].n)best=k;
    }
    return c[best].mcc;
}

/* Operators by country and network code, from the public lists of mobile
 * network codes. Only the US and Argentina are listed whole, so only there
 * can an operator be one that is not; the rest go by their digits. */
typedef struct { uint16_t mcc, mnc; uint8_t name; } net_t;
static const char NAMES[][13]={"AT&T","T-Mobile","Verizon","FirstNet","US Cellular","Sprint","Boost","C Spire",
    "GCI","Cell One","Viaero","CBRS","Claro","Personal","Movistar",
    "Telus","Freedom","Videotron","Bell","ICE","TBaytel","Bell MTS","SaskTel","Rogers","Telcel","Red Comp.",
    "Telekom","Vodafone","O2","A1","Magenta","3","Proximus","Orange","Base","TDC","Telenor","Telia","Elisa","DNA","Tele2",
    "SFR","Free","Bouygues","TIM","Iliad","WindTre","DIGI","NOS","MEO","Odido","KPN","Plus","Play","Eir","ice.net",
    "Vivo","Algar","Entel","WOM","Tigo","eTb","Bitel","Antel","VOX","Copaco","Viva","CNT",
    "Telstra","Optus","One NZ","Spark","2degrees","Globe","SMART","DITO","Indosat","Smartfren","Telkomsel","XL",
    "Maxis","CelcomDigi","U Mobile","AIS","TrueMove H","dtac","SingTel","M1","StarHub",
    "docomo","Rakuten","SoftBank","au","SK Telecom","LG U+","KT","FarEasTone","Chunghwa","Taiwan Mob.",
    "China Mobile","China Unicom","China Tel.","CSL","SmarTone","CMHK","PCCW"};
enum { ATT, TMO, VZW, FNET, USC, SPR, BOOST, CSPIRE, GCI, CELL1, VIAERO, CBRS, CLARO, PERS, MOVI,
    TELUS, FREEDOM, VIDEO, BELL, ICECA, TBAY, MTS, SASK, ROGERS, TELCEL, REDC,
    TELEK, VODA, O2, A1, MAGENTA, THREE, PROX, ORANGE, BASE, TDC, TELEN, TELIA, ELISA, DNA, TELE2,
    SFR, FREE, BOUY, TIM, ILIAD, WIND, DIGI, NOS, MEO, ODIDO, KPN, PLUS, PLAY, EIR, ICENO,
    VIVO, ALGAR, ENTEL, WOM, TIGO, ETB, BITEL, ANTEL, VOX, COPACO, VIVA, CNT,
    TELSTRA, OPTUS, ONENZ, SPARK, TWODEG, GLOBE, SMART, DITO, INDOSAT, SMARTFR, TELKOM, XL,
    MAXIS, CELCOM, UMOB, AIS, TRUEH, DTAC, SINGTEL, M1, STARHUB,
    DOCOMO, RAKUTEN, SOFTB, AU, SKT, LGU, KT, FET, CHT, TWM,
    CMCC, CUCC, CTCC, CSL, SMARTONE, CMHK, PCCW, NAMED };
_Static_assert(sizeof(NAMES)/sizeof(NAMES[0])==NAMED,"a name for every operator");
static const net_t NETS[]={
    {310,410,ATT},{310,280,ATT},{310,30,ATT},{310,150,ATT},{310,170,ATT},{310,380,ATT},{310,560,ATT},{310,680,ATT},{311,180,ATT},
    {313,100,FNET},{313,110,FNET},{313,120,FNET},{313,130,FNET},{313,140,FNET},{312,670,FNET},{312,680,ATT},
    {310,260,TMO},{310,160,TMO},{310,200,TMO},{310,210,TMO},{310,220,TMO},{310,230,TMO},{310,240,TMO},{310,250,TMO},{310,270,TMO},
    {310,300,TMO},{310,310,TMO},{310,490,TMO},{310,660,TMO},{310,800,TMO},{311,882,TMO},{312,250,TMO},
    {310,120,SPR},{311,490,SPR},{311,870,SPR},{311,880,SPR},{312,190,SPR},{312,530,SPR},
    {311,480,VZW},{310,4,VZW},{310,10,VZW},{310,12,VZW},{310,13,VZW},{310,590,VZW},{310,890,VZW},{310,910,VZW},{311,110,VZW},
    {311,270,VZW},{311,390,VZW},{311,481,VZW},{311,482,VZW},{311,483,VZW},{311,484,VZW},{311,485,VZW},{311,486,VZW},{311,487,VZW},{311,488,VZW},{311,489,VZW},
    {311,580,USC},{311,581,USC},{311,582,USC},{311,583,USC},{311,584,USC},{311,585,USC},{311,586,USC},{311,587,USC},{311,588,USC},{311,589,USC},{311,220,USC},{310,66,USC},
    {313,340,BOOST},{311,230,CSPIRE},{310,430,GCI},{311,370,GCI},{310,320,CELL1},{311,40,CELL1},{310,450,VIAERO},{310,740,VIAERO},{315,10,CBRS},
    {722,310,CLARO},{722,320,CLARO},{722,330,CLARO},{722,34,PERS},{722,340,PERS},{722,341,PERS},{722,10,MOVI},{722,70,MOVI},
    /* the rest of the Americas */
    {302,220,TELUS},{302,490,FREEDOM},{302,500,VIDEO},{302,510,VIDEO},{302,610,BELL},{302,620,ICECA},{302,650,TBAY},{302,660,MTS},
    {302,680,SASK},{302,780,SASK},{302,720,ROGERS},{302,721,ROGERS},
    {334,20,TELCEL},{334,50,ATT},{334,90,ATT},{334,140,REDC},
    {724,2,TIM},{724,3,TIM},{724,4,TIM},{724,5,CLARO},{724,6,VIVO},{724,10,VIVO},{724,11,VIVO},{724,32,ALGAR},{724,33,ALGAR},{724,34,ALGAR},
    {730,1,ENTEL},{730,10,ENTEL},{730,2,MOVI},{730,3,CLARO},{730,9,WOM},
    {732,101,CLARO},{732,103,TIGO},{732,111,TIGO},{732,123,MOVI},{732,187,ETB},{732,360,WOM},
    {716,6,MOVI},{716,10,CLARO},{716,15,BITEL},{716,17,ENTEL},{748,1,ANTEL},{748,7,MOVI},{748,10,CLARO},
    {744,1,VOX},{744,2,CLARO},{744,4,TIGO},{744,5,PERS},{744,6,COPACO},{736,1,VIVA},{736,2,ENTEL},{736,3,TIGO},
    {740,0,MOVI},{740,1,CLARO},{740,2,CNT},
    /* Europe */
    {262,1,TELEK},{262,2,VODA},{262,3,O2},{232,1,A1},{232,3,MAGENTA},{232,5,THREE},{206,1,PROX},{206,10,ORANGE},{206,20,BASE},
    {238,1,TDC},{238,2,TELEN},{238,6,THREE},{238,20,TELIA},{244,5,ELISA},{244,12,DNA},{244,91,TELIA},{248,1,TELIA},{248,2,ELISA},{248,3,TELE2},
    {240,1,TELIA},{240,2,THREE},{240,7,TELE2},{242,1,TELEN},{242,2,TELIA},{242,14,ICENO},
    {208,1,ORANGE},{208,10,SFR},{208,15,FREE},{208,20,BOUY},{214,1,VODA},{214,3,ORANGE},{214,7,MOVI},{214,22,DIGI},
    {222,1,TIM},{222,10,VODA},{222,50,ILIAD},{222,88,WIND},{222,99,WIND},{268,1,VODA},{268,2,DIGI},{268,3,NOS},{268,6,MEO},
    {204,2,ODIDO},{204,16,ODIDO},{204,20,ODIDO},{204,4,VODA},{204,8,KPN},{204,10,KPN},
    {260,1,PLUS},{260,2,TMO},{260,3,ORANGE},{260,6,PLAY},{272,1,VODA},{272,3,EIR},{272,5,THREE},
    /* Asia and the Pacific */
    {505,1,TELSTRA},{505,2,OPTUS},{505,3,VODA},{530,1,ONENZ},{530,5,SPARK},{530,24,TWODEG},{515,2,GLOBE},{515,3,SMART},{515,66,DITO},
    {510,1,INDOSAT},{510,9,SMARTFR},{510,10,TELKOM},{510,11,XL},{502,12,MAXIS},{502,13,CELCOM},{502,16,CELCOM},{502,19,CELCOM},{502,18,UMOB},
    {520,3,AIS},{520,4,TRUEH},{520,5,DTAC},{525,1,SINGTEL},{525,3,M1},{525,5,STARHUB},
    {440,10,DOCOMO},{440,11,RAKUTEN},{440,20,SOFTB},{440,21,SOFTB},{440,50,AU},{440,51,AU},{440,52,AU},{440,53,AU},
    {450,5,SKT},{450,6,LGU},{450,4,KT},{450,8,KT},{466,1,FET},{466,5,FET},{466,12,FET},{466,92,CHT},{466,97,TWM},
    {460,0,CMCC},{460,1,CUCC},{460,11,CTCC},{454,0,CSL},{454,3,THREE},{454,6,SMARTONE},{454,12,CMHK},{454,20,PCCW},
};
static bool in_us(unsigned mcc){return mcc>=310 && mcc<=316;}
const char *cell_operator(const lte_plmn_t *p)
{
    for(unsigned i=0;i<sizeof(NETS)/sizeof(NETS[0]);i++)if(NETS[i].mcc==p->mcc && NETS[i].mnc==p->mnc)return NAMES[NETS[i].name];
    return "";
}
bool cell_operator_unknown(const lte_plmn_t *p)
{
    if(p->mcc==1 || p->mcc==999)return true;     /* set aside for tests and private networks */
    return (in_us(p->mcc) || p->mcc==722) && !cell_operator(p)[0];
}
void cell_plmn_text(const lte_plmn_t *p,char *out,size_t n)
{
    snprintf(out,n,"%03u-%0*u",p->mcc,p->mnc_digits==3?3:2,p->mnc);
}
void cell_entry_name(const cell_entry_t *e,char *out,size_t n)
{
    if(!e->named && (e->sources&CELL_BY_C6)){snprintf(out,n,"%sUnnamed",e->sources&CELL_BY_NR?"NR ":"");return;}
    if(!e->named || !e->plmns){snprintf(out,n,"PCI %u",e->pci);return;}
    const char *known=cell_operator(&e->plmn[0]);
    if(known[0])snprintf(out,n,"%s",known);
    else cell_plmn_text(&e->plmn[0],out,n);
}
void cell_why_text(const cell_entry_t *e,unsigned bit,char *out,size_t n)
{
    char now[12]="?",was[12];
    if(e->plmns)cell_plmn_text(&e->plmn[0],now,sizeof(now));
    cell_plmn_text(&e->was_net,was,sizeof(was));
    out[0]=0;
    switch(bit) {
        case CELL_WHY_OPERATOR:
            if(same_net(&e->was_net,&e->plmn[0]))LS_SNPUTS(t_cell_book_operator_list, out,n,"The list of operators it carries changed");
            else LS_SNPRINTF(t_cell_book_operator_was, out,n,"Operator was %s, now %s",was,now);
            break;
        case CELL_WHY_AREA: LS_SNPRINTF(t_cell_book_area_was, out,n,"Area was %u, now %u",e->was_tac,e->tac);break;
        case CELL_WHY_NUMBER: LS_SNPRINTF(t_cell_book_number_was, out,n,"Cell number was %lu, now %lu",(unsigned long)e->was_eci,(unsigned long)e->eci);break;
        case CELL_WHY_UNKNOWN: {
            for(int i=0;i<e->plmns;i++)if(cell_operator_unknown(&e->plmn[i])){cell_plmn_text(&e->plmn[i],now,sizeof(now));break;}
            LS_SNPRINTF(t_cell_book_not_listed, out,n,"Operator %s is not one we list",now);break;
        }
        case CELL_WHY_TWICE: LS_SNPRINTF(t_cell_book_twice, out,n,"Same cell number on %.1f MHz PCI %u",e->twin_hz/1e6,e->twin_pci);break;
        case CELL_WHY_NEWCOMER: LS_SNPRINTF(t_cell_book_newcomer, out,n,"New here, %d dB over the usual cells",e->over_db);break;
        case CELL_WHY_NEIGHBOURS: LS_SNPUTS(t_cell_book_neighbours, out,n,"The usual cells on this channel are gone");break;
    }
}

size_t cell_entry_line(const cell_entry_t *e,char *out,size_t n)
{
    char nets[6*8+1]="";
    for(int i=0;i<e->plmns && e->named;i++) {
        char one[12];cell_plmn_text(&e->plmn[i],one,sizeof(one));
        snprintf(nets+strlen(nets),sizeof(nets)-strlen(nets),"%s%s",i?" ":"",one);
    }
    char was[12]="";if(e->was_net.mcc)cell_plmn_text(&e->was_net,was,sizeof(was));
    int len=LS_SNPRINTF(fmt_cell_book_line, out,n,"C1,%lu,%u,%u,%u,%s,%u,%lu,%u,%d,%d,%u,%lu,%lu,%u,%ld,%ld,%u,%s,%u,%lu,%lu,%u,%d,%lu,%u",
        (unsigned long)e->hz,e->pci,e->n_rb,e->ports,nets,e->tac,(unsigned long)e->eci,
        (unsigned)(e->named|e->tdd<<1|e->barred<<2),e->level10,e->best10,e->looks,(unsigned long)e->first,(unsigned long)e->last,
        (unsigned)(e->sources|e->fix<<7),(long)e->lat6,(long)e->lon6,e->why,was,e->was_tac,(unsigned long)e->was_eci,
        (unsigned long)e->twin_hz,e->twin_pci,e->over_db,(unsigned long)e->why_at,e->band);
    if((e->sources&CELL_BY_NR) && len>0 && (size_t)len<n){
        int extra=snprintf(out+len,n-len,",%lu,%u,%u,%u",(unsigned long)e->nr_mib,e->nr_sfn,e->nr_beam,e->nr_scs);
        if(extra<=0)return 0;
        len+=extra;
    }
    return len>0 && (size_t)len<n?(size_t)len:0;
}
static bool parse_net(const char *s,lte_plmn_t *p)
{
    unsigned part[2]={0,0},digits[2]={0,0};
    for(int k=0;k<2;k++) {
        for(;digits[k]<3 && *s>='0' && *s<='9';s++){part[k]=part[k]*10+(unsigned)(*s-'0');digits[k]++;}
        if(!k && *s++!='-')return false;
    }
    if(digits[0]!=3 || digits[1]<2)return false;
    *p=(lte_plmn_t){.mcc=(uint16_t)part[0],.mnc=(uint16_t)part[1],.mnc_digits=(uint8_t)digits[1]};
    return true;
}
/* Fields are read where they stand: this runs on the receivers' small stacks. */
bool cell_entry_parse(const char *line,cell_entry_t *e)
{
    const char *field[30];unsigned n=0;
    memset(e,0,sizeof(*e));
    for(const char *p=line;n<30;p++) {
        field[n++]=p;
        p+=strcspn(p,",\r\n");
        if(*p!=',')break;
    }
    if((n!=26 && n!=30) || strncmp(field[0],"C1,",3))return false;
#define U(i) ((uint32_t)strtoul(field[i],NULL,10))
#define I(i) ((int32_t)strtol(field[i],NULL,10))
    e->hz=U(1);e->pci=(uint16_t)U(2);e->n_rb=(uint8_t)U(3);e->ports=(uint8_t)U(4);
    for(const char *p=field[5];*p!=',' && e->plmns<LTE_SIB1_PLMNS;) {
        if(!parse_net(p,&e->plmn[e->plmns]))return false;
        e->plmns++;p+=strcspn(p," ,");p+=strspn(p," ");
    }
    e->tac=(uint16_t)U(6);e->eci=U(7);
    e->named=U(8)&1;e->tdd=U(8)&2;e->barred=U(8)&4;
    e->level10=(int16_t)I(9);e->best10=(int16_t)I(10);e->looks=(uint16_t)U(11);e->first=U(12);e->last=U(13);
    e->sources=(uint8_t)(U(14)&127);e->fix=U(14)&128;e->lat6=I(15);e->lon6=I(16);
    e->why=(uint8_t)U(17);if(*field[18]!=',' && !parse_net(field[18],&e->was_net))return false;
    e->was_tac=(uint16_t)U(19);e->was_eci=U(20);e->twin_hz=U(21);e->twin_pci=(uint16_t)U(22);e->over_db=(int16_t)I(23);e->why_at=U(24);e->band=(uint8_t)U(25);
    if(e->sources&CELL_BY_NR){
        if(n!=30 || U(26)>0x7fffff || U(27)>1023 || U(28)>3 || (U(29)!=15 && U(29)!=30) || e->named)return false;
        e->nr_mib=U(26);e->nr_sfn=U(27);e->nr_beam=U(28);e->nr_scs=U(29);
    }
#undef U
#undef I
    return e->hz>=400000000 && e->pci<((e->sources&CELL_BY_NR)?1008:504) && (!e->named || e->plmns);
}
bool cell_book_restore(cell_book_t *b,const cell_entry_t *e)
{
    for(unsigned i=0;i<b->n;i++) {
        const cell_entry_t *o=&b->cell[i];
        if(!((o->sources^e->sources)&CELL_BY_NR) && o->hz==e->hz && o->pci==e->pci &&
           o->tdd==e->tdd && o->named==e->named && o->eci==e->eci)return false;
    }
    if(b->n>=b->max)return false;
    b->cell[b->n]=*e;b->cell[b->n].id=new_id(b);b->cell[b->n++].heard=0;b->revision++;
    return true;
}
unsigned cell_book_since(const cell_book_t *b,uint32_t uptime_s,unsigned *from,cell_entry_t *out,uint8_t *again,unsigned max)
{
    unsigned n=0,i=*from;
    for(;i<b->n && n<max;i++) {
        const cell_entry_t *e=&b->cell[i];
        if(!cell_entry_sure(e) || !e->heard || e->heard<uptime_s)continue;
        unsigned k=0;
        for(unsigned j=0;j<i;j++)k+=b->cell[j].hz==e->hz && b->cell[j].pci==e->pci && cell_entry_sure(&b->cell[j]);
        out[n]=*e;again[n++]=(uint8_t)(k>255?255:k);
    }
    *from=i<b->n?i:0;
    return n;
}
float cell_entry_metres(const cell_entry_t *e,double lat,double lon)
{
    return e->fix?metres(e->lat6,e->lon6,(int32_t)lround(lat*1e6),(int32_t)lround(lon*1e6)):-1;
}
cell_counts_t cell_book_counts(const cell_book_t *b,uint32_t since)
{
    cell_counts_t c={0};
    for(unsigned i=0;i<b->n;i++) {
        const cell_entry_t *e=&b->cell[i];
        if(!cell_entry_sure(e))continue;
        c.total++;c.named+=e->named;c.why+=e->why!=0;c.now+=e->heard && e->heard>=since;
    }
    return c;
}
static bool before(const cell_entry_t *a,const cell_entry_t *b,int order)
{
    if(order==CELL_ORDER_CHANNEL)return a->hz!=b->hz?a->hz<b->hz:a->level10>b->level10;
    if(order==CELL_ORDER_LEVEL && a->level10!=b->level10)return a->level10>b->level10;
    if(a->heard!=b->heard)return a->heard>b->heard;
    if(a->last!=b->last)return a->last>b->last;
    return a->level10>b->level10;
}
unsigned cell_book_list(const cell_book_t *b,int order,int show,uint16_t *out,unsigned max)
{
    unsigned n=0;
    for(unsigned i=0;i<b->n && n<max;i++) {
        const cell_entry_t *e=&b->cell[i];
        if(!cell_entry_sure(e) || (show==CELL_SHOW_NAMED && !e->named) || (show==CELL_SHOW_WHY && !e->why))continue;
        unsigned at=n++;
        while(at && before(e,&b->cell[out[at-1]],order)){out[at]=out[at-1];at--;}
        out[at]=(uint16_t)i;
    }
    return n;
}
