/* LS_TEST_SOURCES: ${APP}/cell/cell_core.c ${APP}/cell/cell_book.c */
/* LS_TEST_INCLUDE: ${APP}/cell */
#include "ls_test.h"
#include "cell_book.h"
#include "cell_core.h"
#include <string.h>

/* Every row there is, as shipped. A baseline's file name, a visit, a LoRa
 * report and an app's index all hold the number on the left: this table only
 * ever grows at its end. */
static const struct { unsigned band; uint32_t low,high,first; } SHIPPED[]={
    /*  0 */{5,869000000,894000000,2400},{8,925000000,960000000,3450},{12,729000000,746000000,5010},{13,746000000,756000000,5180},
    /*  4 */{20,791000000,821000000,6150},{14,758000000,768000000,5280},{17,734000000,746000000,5730},{26,859000000,894000000,8690},
    /*  8 */{71,617000000,652000000,68586},{28,758000000,783000000,9210},{28,778000000,803000000,9410},{2,1930000000,1990000000,600},
    /* 12 */{4,2110000000,2155000000,1950},{25,1930000000,1995000000,8040},{66,2110000000,2200000000,66436},{1,2110000000,2170000000,0},
    /* 16 */{3,1805000000,1880000000,1200},{7,2620000000,2690000000,2750},{30,2350000000,2360000000,9770},{38,2570000000,2620000000,37750},
    /* 20 */{40,2300000000,2400000000,38650},{41,2496000000,2690000000,39650},{48,3550000000u,3700000000u,55240},{29,717000000,728000000,9660},
    /* 24 */{70,1995000000,2020000000,68336},{34,2010000000,2025000000,36200},{39,1880000000,1920000000,38250},{42,3400000000u,3600000000u,41590}};
LS_CASE(no_row_has_moved_and_there_is_room_for_the_mask)
{
    LS_EQ_UINT(cell_band_total,sizeof(SHIPPED)/sizeof(SHIPPED[0]));
    LS_CHECK(cell_band_total<=32);
    for(unsigned i=0;i<cell_band_total;i++) {
        LS_EQ_UINT(cell_bands[i].band,SHIPPED[i].band);LS_EQ_UINT(cell_bands[i].low,SHIPPED[i].low);
        LS_EQ_UINT(cell_bands[i].high,SHIPPED[i].high);LS_EQ_UINT(cell_bands[i].offs,SHIPPED[i].first);
    }
}
static int row_of(unsigned band){for(unsigned i=0;i<cell_band_total;i++)if(cell_bands[i].band==band)return (int)i;return -1;}
static bool has(unsigned region,unsigned band){return cell_region_rows(region)>>row_of(band)&1;}
LS_CASE(a_region_has_its_own_bands_and_none_of_anothers)
{
    static const unsigned us[]={2,4,5,12,13,14,17,25,26,29,30,41,48,66,71};
    for(unsigned i=0;i<sizeof(us)/sizeof(us[0]);i++)LS_CHECK(has(CELL_REGION_US,us[i]));
    LS_CHECK(!has(CELL_REGION_US,20) && !has(CELL_REGION_US,28) && !has(CELL_REGION_US,3));
    LS_CHECK(has(CELL_REGION_EUROPE,20) && has(CELL_REGION_EUROPE,3) && !has(CELL_REGION_EUROPE,12));
    LS_CHECK(has(CELL_REGION_LATIN,28) && has(CELL_REGION_LATIN,4) && !has(CELL_REGION_LATIN,20));
    LS_CHECK(has(CELL_REGION_CHINA,39) && has(CELL_REGION_CHINA,41) && has(CELL_REGION_JAPAN,1));
    LS_EQ_UINT(cell_region_rows(CELL_REGION_ALL),(uint32_t)((1ull<<cell_band_total)-1));
    LS_EQ_UINT(cell_region_rows(CELL_REGION_AUTO),cell_region_rows(CELL_REGION_ALL));
    for(unsigned r=0;r<CELL_REGIONS;r++)LS_CHECK(cell_region_name(r)[0] && cell_region_where(r)[0]);
}
/* The numbers are saved. */
LS_CASE(regions_keep_their_numbers)
{
    LS_CHECK(CELL_REGION_AUTO==0 && CELL_REGION_US==1 && CELL_REGION_CANADA==2 && CELL_REGION_LATIN==3 && CELL_REGION_EUROPE==4 &&
        CELL_REGION_ASIA==5 && CELL_REGION_JAPAN==6 && CELL_REGION_CHINA==7 && CELL_REGION_ALL==8);
}
LS_CASE(a_walk_covers_every_channel_of_the_region_and_takes_none_twice)
{
    static const unsigned reach[]={CELL_REACH_RTL,CELL_REACH_LR,CELL_REACH_HACKRF};
    for(unsigned r=0;r<CELL_REGIONS;r++)for(unsigned k=0;k<3;k++) {
        uint8_t row[32];
        const unsigned n=cell_region_walk(r,reach[k],row);
        LS_CHECK(n>=1 && n<=cell_band_total);
        const uint32_t all=cell_region_rows(r),got=cell_rows_mask(row,n);
        LS_CHECK(!(got&~all));LS_EQ_INT(__builtin_popcount(got),(int)n);
        for(unsigned b=0;b<cell_band_total;b++) {
            if(!(all>>b&1) || !(cell_row_reach(b)&reach[k]))continue;
            for(uint32_t hz=cell_bands[b].low;hz<cell_bands[b].high;hz+=1000000)LS_CHECK(cell_rows_at(hz)&got);
        }
        for(unsigned i=0;i<n;i++) {
            LS_CHECK(cell_row_reach(row[i])&reach[k]);
            for(unsigned j=0;j<n;j++)
                LS_CHECK(i==j || cell_bands[row[i]].low<cell_bands[row[j]].low || cell_bands[row[i]].high>cell_bands[row[j]].high);
        }
    }
    /* The dongle in the US: 12, 13, 14, 26 (which holds 5), 71 and 29. */
    uint8_t row[32];
    LS_EQ_UINT(cell_region_walk(CELL_REGION_US,CELL_REACH_RTL,row),6);
    LS_EQ_UINT(cell_bands[row[0]].band,12);
}
LS_CASE(who_reaches_what)
{
    LS_EQ_UINT(cell_row_reach(0),CELL_REACH_RTL|CELL_REACH_LR|CELL_REACH_HACKRF);
    LS_EQ_UINT(cell_row_reach((unsigned)row_of(41)),CELL_REACH_LR|CELL_REACH_HACKRF);
    LS_EQ_UINT(cell_row_reach((unsigned)row_of(48)),CELL_REACH_HACKRF);
    LS_EQ_UINT(cell_row_reach(cell_band_total),0);
}
/* One frequency, two bands: the region says which. */
static unsigned named(unsigned region,uint32_t hz){unsigned b;cell_region_use(region);LS_CHECK(cell_bands_at(hz,-1,&b,1)==1);return cell_bands[b].band;}
LS_CASE(an_overlap_is_named_by_the_region)
{
    char t[32];
    LS_EQ_UINT(named(CELL_REGION_US,763000000),14);LS_EQ_UINT(named(CELL_REGION_LATIN,763000000),28);
    LS_CHECK(cell_band_label(763000000,-1,t,sizeof(t)));LS_CHECK(!strcmp(t,"B28 / EARFCN 9260"));
    LS_EQ_UINT(named(CELL_REGION_US,2140000000),4);LS_EQ_UINT(named(CELL_REGION_EUROPE,2140000000),1);
    LS_EQ_UINT(named(CELL_REGION_US,2595000000),41);LS_EQ_UINT(named(CELL_REGION_EUROPE,2595000000),38);
    LS_EQ_UINT(named(CELL_REGION_US,881500000),5);LS_EQ_UINT(named(CELL_REGION_JAPAN,881500000),26);
    /* A cell from elsewhere keeps a name, whatever the region is. */
    LS_EQ_UINT(named(CELL_REGION_US,806000000),20);
    /* No region known: both readings, as before there were regions. */
    LS_EQ_UINT(named(CELL_REGION_AUTO,763000000),14);
    LS_CHECK(cell_band_label(763000000,-1,t,sizeof(t)));LS_CHECK(!strcmp(t,"B14 5330/B28 9260"));
    LS_EQ_INT(__builtin_popcount(cell_rows_at(763000000)),2);
}
LS_CASE(the_country_picks_the_region)
{
    static const struct { unsigned mcc,region; } m[]={{310,CELL_REGION_US},{313,CELL_REGION_US},{302,CELL_REGION_CANADA},{334,CELL_REGION_LATIN},
        {722,CELL_REGION_LATIN},{234,CELL_REGION_EUROPE},{655,CELL_REGION_EUROPE},{424,CELL_REGION_EUROPE},{505,CELL_REGION_ASIA},{404,CELL_REGION_ASIA},
        {440,CELL_REGION_JAPAN},{460,CELL_REGION_CHINA},{454,CELL_REGION_ASIA},{1,CELL_REGION_AUTO},{999,CELL_REGION_AUTO},{0,CELL_REGION_AUTO}};
    for(unsigned i=0;i<sizeof(m)/sizeof(m[0]);i++)LS_EQ_UINT(cell_region_for_mcc(m[i].mcc),m[i].region);
    LS_EQ_UINT(cell_region_for_place("US-CO"),CELL_REGION_US);LS_EQ_UINT(cell_region_for_place("CO"),CELL_REGION_LATIN);
    LS_EQ_UINT(cell_region_for_place("CA-ON"),CELL_REGION_CANADA);LS_EQ_UINT(cell_region_for_place("DE"),CELL_REGION_EUROPE);
    LS_EQ_UINT(cell_region_for_place("AU-NSW"),CELL_REGION_ASIA);LS_EQ_UINT(cell_region_for_place("JP"),CELL_REGION_JAPAN);
    LS_EQ_UINT(cell_region_for_place(""),CELL_REGION_AUTO);LS_EQ_UINT(cell_region_for_place(NULL),CELL_REGION_AUTO);
    LS_EQ_UINT(cell_region_for_place("XX"),CELL_REGION_AUTO);
}
LS_CASE(the_cells_vote_for_the_country)
{
    static cell_entry_t room[8];cell_book_t b;
    cell_book_init(&b,room,8);LS_EQ_UINT(cell_book_country(&b,false),0);
    static const struct { uint16_t mcc; uint32_t heard; } c[]={{310,0},{310,0},{310,0},{262,5},{262,9},{999,9},{999,9},{999,9}};
    for(unsigned i=0;i<8;i++){room[i].named=true;room[i].plmns=1;room[i].plmn[0].mcc=c[i].mcc;room[i].heard=c[i].heard;}
    b.n=8;
    LS_EQ_UINT(cell_book_country(&b,true),262);         /* what is on air here, */
    LS_EQ_UINT(cell_book_country(&b,false),310);        /* against the list from home */
    room[3].named=room[4].named=false;LS_EQ_UINT(cell_book_country(&b,true),0);
}
LS_CASE(operators_abroad_have_names_and_a_gap_in_the_list_is_not_a_warning)
{
    LS_CHECK(!strcmp(cell_operator(&(lte_plmn_t){.mcc=262,.mnc=2,.mnc_digits=2}),"Vodafone"));
    LS_CHECK(!strcmp(cell_operator(&(lte_plmn_t){.mcc=302,.mnc=720,.mnc_digits=3}),"Rogers"));
    LS_CHECK(!strcmp(cell_operator(&(lte_plmn_t){.mcc=440,.mnc=10,.mnc_digits=2}),"docomo"));
    LS_CHECK(!strcmp(cell_operator(&(lte_plmn_t){.mcc=460,.mnc=0,.mnc_digits=2}),"China Mobile"));
    LS_CHECK(!cell_operator_unknown(&(lte_plmn_t){.mcc=234,.mnc=77,.mnc_digits=2}));
    LS_CHECK(!cell_operator_unknown(&(lte_plmn_t){.mcc=262,.mnc=77,.mnc_digits=2}));
    LS_CHECK(cell_operator_unknown(&(lte_plmn_t){.mcc=310,.mnc=999,.mnc_digits=3}));
    LS_CHECK(cell_operator_unknown(&(lte_plmn_t){.mcc=1,.mnc=1,.mnc_digits=2}));
}
LS_CASE(the_new_bands_have_their_duplex)
{
    LS_EQ_UINT(cell_duplex(2595000000),2);LS_EQ_UINT(cell_duplex(3625000000u),2);LS_EQ_UINT(cell_duplex(1900000000),2);
    LS_EQ_UINT(cell_duplex(1842500000),1);LS_EQ_UINT(cell_duplex(2140000000),1);LS_EQ_UINT(cell_duplex(722000000),1);
    LS_EQ_UINT(cell_duplex(2015000000),3);LS_EQ_UINT(cell_duplex(2007500000),1);LS_EQ_UINT(cell_duplex(2655000000),3);
}
