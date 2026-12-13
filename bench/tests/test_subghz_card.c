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
