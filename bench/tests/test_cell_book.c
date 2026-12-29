/* LS_TEST_SOURCES: ${APP}/cell/cell_book.c */
/* LS_TEST_INCLUDE: ${APP}/cell ${FW}/components/lakeshark */
#include "ls_test.h"
#include "cell_book.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static cell_entry_t room[32];
static cell_book_t book;
static lte_sib1_t att(uint32_t eci)
{
    lte_sib1_t s={.plmns=2,.cell_id=eci,.tac=4120,.band=12};
    s.plmn[0]=(lte_plmn_t){310,410,3,false};s.plmn[1]=(lte_plmn_t){313,100,3,false};
    return s;
}
static cell_place_t place(uint32_t hz,uint32_t t)
{
    return (cell_place_t){.hz=hz,.unix_s=1766000000+t,.uptime_s=100+t,.source=CELL_BY_HACKRF};
}
static unsigned look(uint32_t hz,uint32_t t,uint16_t pci,int level10,const lte_sib1_t *s)
{
    cell_place_t at=place(hz,t);
    cell_heard_t h={.pci=pci,.level10=(int16_t)level10,.n_rb=50,.ports=4,.mib_sure=true,.sib1=s};
    return cell_book_look(&book,&at,&h,1,NULL);
}
LS_CASE(a_cell_is_kept_once_with_its_best_level_and_times)
{
    cell_book_init(&book,room,32);lte_sib1_t s=att(17945873);
    LS_EQ_INT(look(740000000,0,95,-950,NULL),1);
    LS_EQ_INT(look(740000000,10,95,-880,&s),0);
    LS_EQ_INT(look(740000000,20,95,-990,NULL),0);
    LS_EQ_INT(book.n,1);
    const cell_entry_t *e=&book.cell[0];
    LS_CHECK(e->named);LS_EQ_INT(e->eci,17945873);LS_EQ_INT(e->tac,4120);LS_EQ_INT(e->looks,3);
    LS_EQ_INT(e->best10,-880);LS_EQ_INT(e->level10,-990);LS_EQ_INT(e->last-e->first,20);LS_EQ_INT(e->why,0);
    char name[24];cell_entry_name(e,name,sizeof(name));LS_EQ_STR(name,"AT&T");
}
LS_CASE(one_unbacked_sight_is_not_listed)
{
    cell_book_init(&book,room,32);
    cell_place_t at=place(740000000,0);
    cell_heard_t h={.pci=9,.level10=-1100,.n_rb=25,.ports=2,.mib_sure=false};
    cell_book_look(&book,&at,&h,1,NULL);
    uint16_t list[8];
    LS_EQ_INT(book.cell[0].n_rb,0);LS_EQ_INT(cell_book_list(&book,CELL_ORDER_NEWEST,CELL_SHOW_ALL,list,8),0);
    cell_book_look(&book,&at,&h,1,NULL);
    LS_EQ_INT(cell_book_list(&book,CELL_ORDER_NEWEST,CELL_SHOW_ALL,list,8),1);
    LS_EQ_INT(cell_book_list(&book,CELL_ORDER_NEWEST,CELL_SHOW_NAMED,list,8),0);
}
LS_CASE(targeted_name_is_kept_through_another_sweep_and_in_the_saved_book)
{
    cell_book_init(&book,room,32);
    cell_place_t at=place(2123700000u,0);
    at.source=CELL_BY_RTL;
    cell_heard_t heard[2]={
        {.pci=47,.level10=-690,.n_rb=25,.ports=2,.mib_sure=true},
        {.pci=48,.level10=-970,.n_rb=25,.ports=2,.mib_sure=true},
    };
    cell_book_look(&book,&at,heard,2,NULL);
    LS_EQ_INT(cell_book_counts(&book,0).named,0);
    const lte_sib1_t broadcast={.plmns=1,.plmn={{901,98,2,false}},.cell_id=417,.tac=203};
    cell_heard_t name=heard[0];
    name.level10=CELL_LEVEL_NONE;name.sib1=&broadcast;
    at.uptime_s++;at.identity_only=true;
    LS_EQ_INT(cell_book_look(&book,&at,&name,1,NULL),0);
    LS_EQ_INT(book.channel[0].looks,1);
    LS_EQ_INT(book.cell[0].level10,-690);
    at.identity_only=false;at.uptime_s+=30;
    cell_book_look(&book,&at,heard,2,NULL);
    LS_EQ_INT(cell_book_counts(&book,0).named,1);
    char line[CELL_LINE_MAX];
    cell_entry_line(&book.cell[0],line,sizeof(line));
    cell_entry_t saved;
    LS_CHECK(cell_entry_parse(line,&saved));
    cell_book_init(&book,room,32);
    LS_CHECK(cell_book_restore(&book,&saved));
    LS_EQ_INT(cell_book_counts(&book,at.uptime_s).now,0);
    LS_EQ_INT(cell_book_counts(&book,at.uptime_s).named,1);
    LS_EQ_INT(book.cell[0].eci,broadcast.cell_id);
    LS_EQ_INT(book.cell[0].plmn[0].mnc,broadcast.plmn[0].mnc);
    /* A saved cell and a fresh sight with no location join after a new read. */
    heard[0].level10=-630;at.uptime_s+=30;
    LS_EQ_INT(cell_book_look(&book,&at,heard,1,NULL),1);
    at.uptime_s++;at.identity_only=true;
    LS_EQ_INT(cell_book_look(&book,&at,&name,1,NULL),0);
    LS_EQ_INT(book.n,1);
    LS_EQ_INT(book.cell[0].level10,-630);
    LS_EQ_INT(book.cell[0].best10,-630);
}
LS_CASE(changes_of_operator_area_and_number_say_what_they_were)
{
    char text[80];lte_sib1_t s=att(17945873);
    cell_book_init(&book,room,32);look(740000000,0,95,-900,&s);
    s.tac=40001;look(740000000,60,95,-900,&s);
    LS_EQ_INT(book.cell[0].why,CELL_WHY_AREA);
    cell_why_text(&book.cell[0],CELL_WHY_AREA,text,sizeof(text));LS_EQ_STR(text,"Area was 4120, now 40001");
    s.plmn[0]=(lte_plmn_t){310,260,3,false};look(740000000,90,95,-900,&s);
    LS_EQ_INT(book.cell[0].why,CELL_WHY_AREA|CELL_WHY_OPERATOR);
    cell_why_text(&book.cell[0],CELL_WHY_OPERATOR,text,sizeof(text));LS_EQ_STR(text,"Operator was 310-410, now 310-260");
    /* Another number on the same channel and PCI, here: its own entry, flagged. */
    lte_sib1_t other=att(77);other.plmn[0]=s.plmn[0];
    LS_EQ_INT(look(740000000,120,95,-900,&other),1);
    LS_EQ_INT(book.cell[1].why,CELL_WHY_NUMBER);
    cell_why_text(&book.cell[1],CELL_WHY_NUMBER,text,sizeof(text));LS_EQ_STR(text,"Cell number was 17945873, now 77");
    uint16_t list[8];LS_EQ_INT(cell_book_list(&book,CELL_ORDER_LEVEL,CELL_SHOW_WHY,list,8),2);
}
LS_CASE(a_cell_heard_along_the_road_stays_one_entry_until_out_of_its_reach)
{
    lte_sib1_t a=att(1000);
    cell_book_init(&book,room,32);
    cell_place_t at=place(740000000,0);at.fix=true;at.lat6=41150000;at.lon6=-81360000;
    cell_heard_t h={.pci=95,.level10=-900,.n_rb=50,.ports=4,.mib_sure=true,.sib1=&a};
    cell_book_look(&book,&at,&h,1,NULL);
    h.sib1=NULL;h.level10=-1000;at.lat6+=30000;at.uptime_s+=60;      /* 2 miles on */
    cell_book_look(&book,&at,&h,1,NULL);
    LS_EQ_INT(book.n,1);LS_EQ_INT(book.cell[0].looks,2);
    LS_NEAR(cell_entry_metres(&book.cell[0],41.18,-81.36),3340,40);
    at.lat6+=30000;at.uptime_s+=60;                                  /* 4 miles: another mast's */
    cell_book_look(&book,&at,&h,1,NULL);
    LS_EQ_INT(book.n,2);LS_CHECK(!book.cell[1].named);
    /* What a drive reads: the entries heard since, in pieces, told apart. */
    cell_entry_t out[1];uint8_t again[1];unsigned from=0;
    LS_EQ_INT(cell_book_since(&book,0,&from,out,again,1),1);LS_EQ_INT(from,1);LS_EQ_INT(again[0],0);LS_CHECK(out[0].named);
    LS_EQ_INT(cell_book_since(&book,0,&from,out,again,1),1);LS_EQ_INT(from,0);LS_EQ_INT(again[0],1);
    LS_EQ_INT(cell_book_since(&book,at.uptime_s,&from,out,again,1),1);LS_CHECK(!out[0].named);
}
LS_CASE(levels_are_kept_per_cell_in_order_and_follow_a_merge)
{
    static cell_sample_t ring[8];cell_sample_t got[8];
    lte_sib1_t a=att(1000);
    cell_book_init(&book,room,32);cell_book_samples(&book,ring,8);
    look(740000000,0,95,-950,NULL);look(763000000,1,266,-800,NULL);look(740000000,2,95,-900,NULL);
    LS_EQ_INT(cell_book_levels(&book,book.cell[0].id,got,8),2);
    LS_EQ_INT(got[0].level10,-950);LS_EQ_INT(got[1].level10,-900);LS_EQ_INT(got[1].uptime_s-got[0].uptime_s,2);
    look(740000000,3,95,CELL_LEVEL_NONE,&a);              /* a name, no level */
    LS_EQ_INT(book.n,2);LS_EQ_INT(cell_book_levels(&book,book.cell[0].id,got,8),2);
    /* The ring keeps the newest, and one entry's newest when asked for fewer. */
    for(int k=0;k<10;k++)look(740000000,10+k,95,-900-k,NULL);
    LS_EQ_INT(cell_book_levels(&book,book.cell[0].id,got,8),8);LS_EQ_INT(got[0].level10,-902);LS_EQ_INT(got[7].level10,-909);
    LS_EQ_INT(cell_book_levels(&book,book.cell[0].id,got,3),3);LS_EQ_INT(got[2].level10,-909);
    LS_EQ_INT(cell_book_levels(&book,book.cell[1].id,got,8),0);
}
LS_CASE(the_same_pci_in_another_town_is_another_cell_and_no_change)
{
    lte_sib1_t a=att(1000),b=att(2000);
    cell_book_init(&book,room,32);
    cell_place_t at=place(740000000,0);at.fix=true;at.lat6=41150000;at.lon6=-81360000;
    cell_heard_t h={.pci=95,.level10=-900,.n_rb=50,.ports=4,.mib_sure=true,.sib1=&a};
    cell_book_look(&book,&at,&h,1,NULL);
    at.lat6+=100000;at.uptime_s+=900;h.sib1=NULL;        /* 7 miles north, not read yet */
    LS_EQ_INT(cell_book_look(&book,&at,&h,1,NULL),1);
    h.sib1=&b;LS_EQ_INT(cell_book_look(&book,&at,&h,1,NULL),0);
    LS_EQ_INT(book.n,2);LS_EQ_INT(book.cell[1].eci,2000);LS_EQ_INT(book.cell[1].why,0);LS_EQ_INT(book.cell[0].why,0);
    LS_CHECK(book.cell[1].fix);LS_EQ_INT(book.cell[1].lat6,41250000);
}
LS_CASE(test_codes_and_unlisted_operators_are_pointed_out)
{
    char text[80];lte_sib1_t s=att(5);s.plmns=1;
    s.plmn[0]=(lte_plmn_t){1,1,2,false};
    cell_book_init(&book,room,32);look(751000000,0,3,-900,&s);
    LS_EQ_INT(book.cell[0].why,CELL_WHY_UNKNOWN);
    cell_why_text(&book.cell[0],CELL_WHY_UNKNOWN,text,sizeof(text));LS_EQ_STR(text,"Operator 001-01 is not one we list");
    lte_plmn_t p={310,999,3,false};LS_CHECK(cell_operator_unknown(&p));
    p=(lte_plmn_t){262,1,2,false};LS_CHECK(!cell_operator_unknown(&p));      /* no list for Germany */
    p=(lte_plmn_t){311,480,3,false};LS_CHECK(!cell_operator_unknown(&p));LS_EQ_STR(cell_operator(&p),"Verizon");
    p=(lte_plmn_t){722,310,3,false};LS_EQ_STR(cell_operator(&p),"Claro");
}
LS_CASE(one_number_on_two_channels_at_once_marks_both)
{
    char text[80];lte_sib1_t s=att(500);
    cell_book_init(&book,room,32);
    look(740000000,0,95,-900,&s);look(763000000,30,12,-900,&s);
    LS_EQ_INT(book.cell[0].why,CELL_WHY_TWICE);LS_EQ_INT(book.cell[1].why,CELL_WHY_TWICE);
    cell_why_text(&book.cell[0],CELL_WHY_TWICE,text,sizeof(text));LS_EQ_STR(text,"Same cell number on 763.0 MHz PCI 12");
    /* Hours apart it is a network that moved the cell. */
    cell_book_init(&book,room,32);
    look(740000000,0,95,-900,&s);look(763000000,7200,12,-900,&s);
    LS_EQ_INT(book.cell[1].why,0);
}
static unsigned pair(uint32_t t,uint16_t a,int la,uint16_t b,int lb)
{
    cell_place_t at=place(740000000,t);
    cell_heard_t h[2]={{.pci=a,.level10=(int16_t)la,.n_rb=50,.ports=2,.mib_sure=true},{.pci=b,.level10=(int16_t)lb,.n_rb=50,.ports=2,.mib_sure=true}};
    return cell_book_look(&book,&at,h,2,NULL);
}
LS_CASE(a_much_stronger_newcomer_is_noticed_only_on_a_channel_that_is_known)
{
    char text[80];
    cell_book_init(&book,room,32);
    for(unsigned k=0;k<6;k++)pair(k*10,95,-900,235,-960);
    LS_EQ_INT(book.cell[0].why|book.cell[1].why,0);
    pair(70,95,-900,300,-980);                               /* new and weak: nothing */
    LS_EQ_INT(book.cell[2].why,0);
    pair(80,95,-900,200,-700);
    LS_EQ_INT(book.cell[3].why,CELL_WHY_NEWCOMER);
    cell_why_text(&book.cell[3],CELL_WHY_NEWCOMER,text,sizeof(text));LS_EQ_STR(text,"New here, 20 dB over the usual cells");
    /* On the first looks at a channel everything is new. */
    cell_book_init(&book,room,32);pair(0,95,-900,200,-600);
    LS_EQ_INT(book.cell[1].why,0);
}
LS_CASE(usual_cells_all_gone_and_others_in_their_place)
{
    cell_book_init(&book,room,32);
    for(unsigned k=0;k<6;k++)pair(k*10,95,-900,235,-960);
    pair(70,10,-950,11,-960);pair(80,10,-950,11,-960);
    LS_EQ_INT(book.cell[2].why,0);                           /* two misses can be fading */
    pair(90,10,-950,11,-960);
    LS_EQ_INT(book.cell[2].why,CELL_WHY_NEIGHBOURS);LS_EQ_INT(book.cell[3].why,CELL_WHY_NEIGHBOURS);
    /* Down the road the same change means nothing. */
    cell_book_init(&book,room,32);
    cell_heard_t h[2]={{.pci=95,.level10=-900,.n_rb=50,.ports=2,.mib_sure=true},{.pci=235,.level10=-950,.n_rb=50,.ports=2,.mib_sure=true}};
    for(unsigned k=0;k<12;k++) {
        cell_place_t at=place(740000000,k*10);at.fix=true;at.lat6=41150000+(k>5)*20000;at.lon6=-81360000;
        if(k==6){h[0].pci=10;h[1].pci=11;}
        cell_book_look(&book,&at,h,2,NULL);
    }
    for(unsigned i=0;i<book.n;i++)LS_EQ_INT(book.cell[i].why,0);
}
LS_CASE(saved_lines_read_back_and_join_what_is_heard_again)
{
    lte_sib1_t s=att(17945873);char line[CELL_LINE_MAX];cell_entry_t back;
    cell_book_init(&book,room,32);look(740000000,0,95,-900,&s);s.tac=9;look(740000000,5,95,-870,&s);
    LS_CHECK(cell_entry_line(&book.cell[0],line,sizeof(line))>0);
    LS_CHECK(cell_entry_parse(line,&back));
    back.heard=book.cell[0].heard;back.id=book.cell[0].id;   /* neither is saved */
    LS_CHECK(!memcmp(&back,&book.cell[0],sizeof(back)));
    char tight[20];LS_EQ_INT(cell_entry_line(&book.cell[0],tight,sizeof(tight)),0);
    LS_CHECK(!cell_entry_parse("C1,740000000,95",&back));LS_CHECK(!cell_entry_parse("",&back));LS_CHECK(!cell_entry_parse("C2,1",&back));
    char bad[CELL_LINE_MAX];snprintf(bad,sizeof(bad),"%s",line);memcpy(strstr(bad,",95,"),",944",4);
    LS_CHECK(cell_entry_parse(line,&back));
    /* After a restart: heard without its number first, then with it. One entry. */
    cell_book_init(&book,room,32);LS_CHECK(cell_book_restore(&book,&back));LS_CHECK(!cell_book_restore(&book,&back));
    look(740000000,50,95,-900,NULL);LS_EQ_INT(book.n,2);
    look(740000000,60,95,-900,&s);LS_EQ_INT(book.n,1);
    LS_EQ_INT(book.cell[0].eci,17945873);LS_EQ_INT(book.cell[0].looks,4);LS_EQ_INT(book.cell[0].why,CELL_WHY_AREA);
}
LS_CASE(a_full_book_lets_the_nameless_and_oldest_go)
{
    cell_book_init(&book,room,3);lte_sib1_t s=att(1);
    look(740000000,0,1,-900,&s);look(740000000,10,2,-900,NULL);look(740000000,20,3,-900,NULL);
    look(740000000,30,4,-900,NULL);
    LS_EQ_INT(book.n,3);LS_EQ_INT(book.cell[0].pci,1);LS_EQ_INT(book.cell[1].pci,4);LS_EQ_INT(book.cell[2].pci,3);
}

LS_CASE(low_band_and_c6_share_a_book_without_merging_nr_with_lte)
{
    cell_book_init(&book,room,32);
    lte_sib1_t id=att(1);
    cell_place_t at=place(740000000,0);
    at.source=CELL_BY_LR;
    cell_heard_t h={.pci=95,.level10=-870,.sib1=&id};
    cell_book_look(&book,&at,&h,1,NULL);
    at.hz=2150000000u;at.source=CELL_BY_C6;
    id=att(2);h.level10=CELL_LEVEL_NONE;
    cell_book_look(&book,&at,&h,1,NULL);
    at.source|=CELL_BY_NR;h.sib1=NULL;h.nr_sfn=990;h.nr_scs=15;h.nr_mib=123;
    cell_book_look(&book,&at,&h,1,NULL);
    h.pci=901;
    cell_book_look(&book,&at,&h,1,NULL);
    LS_EQ_INT(book.n,4);
    LS_CHECK(book.cell[0].named && book.cell[1].named && !book.cell[2].named);
    char line[CELL_LINE_MAX];cell_entry_t back;
    LS_CHECK(cell_entry_line(&book.cell[3],line,sizeof(line))>0);
    LS_CHECK(cell_entry_parse(line,&back));
    LS_EQ_INT(back.nr_sfn,990);LS_EQ_INT(back.pci,901);
    LS_CHECK(!back.named && back.sources==(CELL_BY_C6|CELL_BY_NR));
}
