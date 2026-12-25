#include <string.h>
#include "ls_test.h"
#include "../../components/apps/tui/screens/ext/subghz_card.h"

LS_CASE(read_opens_only_for_a_new_capture_then_keeps_its_identity)
{
    subghz_card_t card={0};
    subghz_card_arm(&card,7);
    LS_CHECK(!subghz_card_arrived(&card,7,21));
    LS_CHECK(!subghz_card_arrived(&card,8,0));
    LS_CHECK(subghz_card_arrived(&card,8,42));
    LS_EQ_UINT(card.capture,42);
    card.info=true;
    LS_CHECK(!subghz_card_arrived(&card,9,77));
    LS_CHECK(card.info);
    LS_EQ_UINT(card.capture,42);
}

LS_CASE(raw_can_replace_the_last_card_and_the_info_view_resets)
{
    subghz_card_t card={.capture=12,.info=true};
    subghz_card_arm(&card,UINT32_MAX);
    LS_CHECK(subghz_card_arrived(&card,0,13));
    LS_CHECK(!card.info && !card.waiting);
    LS_EQ_UINT(card.capture,13);
    subghz_card_open(&card,0);
    LS_EQ_UINT(card.capture,0);
}

LS_CASE(a_burst_draws_to_scale_and_loses_no_short_pulse)
{
    /* 100 on, 300 off, 400 on over eight columns: a column is 100 us */
    const int32_t edge[]={100,-300,400};
    uint8_t col[8];
    subghz_wave_columns(edge,3,col,8);
    const uint8_t want[8]={2,3,1,1,3,2,2,2};
    LS_CHECK(!memcmp(col,want,8));
    /* a pulse far below a column still marks one */
    const int32_t thin[]={-10000,5,-10000};
    subghz_wave_columns(thin,3,col,8);
    int on=0;
    for(int i=0;i<8;i++)on+=(col[i]&2)!=0;
    LS_CHECK(on==1 || on==2);
    subghz_wave_columns(thin,0,col,8);
    for(int i=0;i<8;i++)LS_EQ_INT(col[i],0);
}

LS_CASE(a_burst_cell_puts_on_at_the_top_and_off_at_the_foot)
{
    LS_EQ_INT(subghz_wave_cell(2,2,0,3),0x01|0x08);
    LS_EQ_INT(subghz_wave_cell(2,2,1,3),0);
    LS_EQ_INT(subghz_wave_cell(1,0,2,3),0x40);
    LS_EQ_INT(subghz_wave_cell(3,0,1,3),0x47);
}
