#include "ls_test.h"
/* Exercise the numpad callback with the production screen's narrowing path. */
#include "../../components/apps/tui/screens/ext/scr_labs.c"
bool ls_tui_is_square(void) { return false; }

static unsigned fsk_requests, lora_requests;
static ls_fsk_cfg_t accepted_fsk;
static uint32_t radio_caps;
uint32_t ls_lora_caps(void) { return radio_caps; }
bool ls_field_configure_fsk(const ls_fsk_cfg_t *cfg)
{
    fsk_requests++;
    accepted_fsk = *cfg;
    return true;
}
bool ls_field_configure(const ls_lora_cfg_t *cfg)
{
    (void)cfg; lora_requests++; return true;
}

LS_CASE(payload_and_integer_fields_cannot_wrap_or_round_before_validation)
{
    fsk_requests = 0;
    s_fsk_setting = 5;
    set_fsk_number(257);
    set_fsk_number(256);
    set_fsk_number(-1);
    set_fsk_number(1.5);
    LS_EQ_UINT(fsk_requests, 0);
    LS_CHECK(strstr(s_feedback, "Not accepted") != NULL);
    set_fsk_number(255);
    LS_EQ_UINT(fsk_requests, 1); LS_EQ_UINT(accepted_fsk.payload_bytes, 255);
    for (int setting = 1; setting <= 4; setting++) {
        s_fsk_setting = setting;
        set_fsk_number(4294968496.0);
        set_fsk_number(-1);
        set_fsk_number(1200.5);
        set_fsk_number(NAN);
        set_fsk_number(INFINITY);
    }
    LS_EQ_UINT(fsk_requests, 1);
    s_fsk_setting = 4;
    set_fsk_number(UINT32_MAX);
    LS_EQ_UINT(fsk_requests, 2); LS_EQ_UINT(accepted_fsk.sync_word, UINT32_MAX);
}

LS_CASE(fsk_frequency_keeps_fractional_mhz_entry)
{
    lora_requests = 0; s_fsk_setting = 0;
    set_fsk_number(152.6);
    LS_EQ_UINT(lora_requests, 1);
    set_fsk_number(1e100);
    LS_EQ_UINT(lora_requests, 1);
}

LS_CASE(hf_frequency_entry_is_lr2021_receive_only)
{
    lora_requests = 0; s_setting = 0; radio_caps = LS_LORA_CAP_BAND_1G5_2G5;
    set_number(2400); set_number(2500); set_number(1900); set_number(2200);
    LS_EQ_UINT(lora_requests, 4);
    set_number(2300); set_number(1899); set_number(2500.1); set_number(1e100);
    LS_EQ_UINT(lora_requests, 4);
    radio_caps = 0;
    set_number(2400); set_number(959.1);
    LS_EQ_UINT(lora_requests, 4);
    set_number(959); LS_EQ_UINT(lora_requests, 5);
    radio_caps = LS_LORA_CAP_BAND_1G5_2G5; s_fsk_setting = 0;
    set_fsk_number(2440); LS_EQ_UINT(lora_requests, 6);
    radio_caps = 0;
}

LS_CASE(option_numeric_setters_keep_fractional_frequency_and_integer_validation)
{
    lora_requests = fsk_requests = 0; radio_caps = 0;
    s.config.freq_hz = 910525000;
    ls_opt_t row = { .arg = 0 };
    LS_NEAR(o_lora_num(&row), 910.525, .00001);
    o_lora_set(&row, o_lora_num(&row) + .025);
    LS_EQ_UINT(lora_requests, 1);
    row.arg = 1; o_lora_set(&row, 12); o_lora_set(&row, 13);
    LS_EQ_UINT(lora_requests, 2);
    s.fsk.payload_bytes = 64; row.arg = 5;
    o_fsk_set(&row, o_fsk_num(&row) + 1);
    LS_EQ_UINT(fsk_requests, 1); LS_EQ_UINT(accepted_fsk.payload_bytes, 65);
    o_fsk_set(&row, 256); LS_EQ_UINT(fsk_requests, 1);
}

/* Every lab is a card on the LABS page, HUNT and ZIGBEE marked LR2021, and
   the card picked on the way back is the lab just left. SPECTRUM (RF SURVEY
   or COMPASS left the worker sweeping) comes back to PACKETS. */
LS_CASE(every_lab_is_a_card_and_the_page_returns_to_the_one_left)
{
    LS_EQ_INT(C_N, 6);
    LS_CHECK(!strcmp(CARDS[C_HUNT].name, "HUNT") && CARDS[C_HUNT].lr && CARDS[C_ZIGBEE].lr && !CARDS[C_POCSAG].lr);
    s_x = X_NONE;
    s.mode = LS_LAB_GFSK;     LS_EQ_INT(card_now(), C_GFSK);
    s.mode = LS_LAB_POCSAG;   LS_EQ_INT(card_now(), C_POCSAG);
    s.mode = LS_LAB_BEARING;  LS_EQ_INT(card_now(), C_BEARING);
    s.mode = LS_LAB_SPECTRUM; LS_EQ_INT(card_now(), C_PACKETS);
    s_x = X_HUNT;   LS_EQ_INT(card_now(), C_HUNT);
    s_x = X_ZIGBEE; LS_EQ_INT(card_now(), C_ZIGBEE);
    s_x = X_NONE;
}
