/* LS_TEST_SOURCES: ls_lora.c, ls_lora_sx126x.c, ls_lora_lr20xx.c, ls_lora_port.c and ls_spi.c
 *
 * Issue 34: the T-Display-P4 keyboard's own radios share the LoRa radio's SPI
 * lines and hold MISO low until they are parked, and parking needs the keyboard
 * found first. The LoRa radio is started long before the UI looks for one, so
 * the driver has to look for itself.
 */

#include "lora_fakes.h"
#include "ls_lora_port.h"

static bool kb_fitted, kb_found;
static int kb_starts, parks;
/* What it takes to free the bus: parking, the rail switched off and on, the
   rail left off, or nothing (a fault in the keyboard). */
static enum { BY_PARK, BY_CYCLE, BY_OFF, BY_NOTHING } freed;
static bool rail_on, rail_was_off;
static int rail_calls;

esp_err_t ls_keypad_start(void)
{
    kb_starts++;
    if (!kb_fitted) return ESP_ERR_NOT_FOUND;
    kb_found = true;
    return ESP_OK;
}
bool ls_keypad_present(void) { return kb_found; }
/* As ls_mixrf.c: nothing happens until the keyboard has been found. */
void ls_mixrf_park(void)
{
    if (!kb_found) return;
    parks++;
    rail_on = true;
    if (freed == BY_PARK) fk.kind = FK_LR;
}
bool ls_mixrf_rail(bool on, int *readback)
{
    if (!kb_found) return false;
    rail_calls++;
    if (!on) rail_was_off = true;
    rail_on = on;
    fk.kind = (freed == BY_CYCLE && on && rail_was_off) || (freed == BY_OFF && !on) ? FK_LR : FK_ALL_00;
    if (readback) *readback = on;
    return true;
}
static void keyboard_that_frees(int how)
{
    fk_install(FK_ALL_00);
    freed = how;
    kb_fitted = true;
    kb_found = false;
    rail_on = rail_was_off = false;
    parks = rail_calls = 0;
}

LS_CASE(a_keyboard_fitted_at_power_on_is_parked_before_the_first_look)
{
    keyboard_that_frees(BY_PARK);
    LS_EQ_INT(ls_lora_start(), ESP_OK);
    LS_EQ_INT(ls_lora_chip(), LS_LORA_CHIP_LR20XX);
    LS_CHECK(parks >= 1);
    LS_EQ_INT(rail_calls, 0);
    ls_lora_stop();
}

LS_CASE(a_later_start_parks_a_keyboard_that_has_lost_its_power_since)
{
    keyboard_that_frees(BY_PARK);
    kb_found = true;
    LS_EQ_INT(ls_lora_start(), ESP_OK);
    LS_CHECK(parks >= 1);
    LS_EQ_INT(rail_calls, 0);
    ls_lora_stop();
}

LS_CASE(no_keyboard_changes_nothing)
{
    fk_install(FK_LR);
    kb_fitted = kb_found = false;
    parks = 0;
    LS_EQ_INT(ls_lora_start(), ESP_OK);
    LS_EQ_INT(parks, 0);
    ls_lora_stop();
}

LS_CASE(a_keyboard_radio_that_parking_does_not_free_has_its_power_cycled)
{
    keyboard_that_frees(BY_CYCLE);
    LS_EQ_INT(ls_lora_start(), ESP_OK);
    LS_EQ_INT(ls_lora_chip(), LS_LORA_CHIP_LR20XX);
    LS_CHECK(rail_on);
    ls_lora_stop();
}

LS_CASE(a_bus_free_only_with_the_keyboard_radios_off_leaves_them_off)
{
    keyboard_that_frees(BY_OFF);
    LS_EQ_INT(ls_lora_start(), ESP_OK);
    LS_CHECK(!rail_on);
    ls_lora_stop();
}

LS_CASE(a_bus_nothing_frees_is_still_not_found_and_the_rail_goes_back_on)
{
    keyboard_that_frees(BY_NOTHING);
    LS_EQ_INT(ls_lora_start(), ESP_ERR_NOT_FOUND);
    LS_CHECK(rail_calls > 0);
    LS_CHECK(rail_on);
}

LS_CASE(the_rail_is_left_alone_when_the_radio_answers_or_no_keyboard_is_fitted)
{
    keyboard_that_frees(BY_PARK);
    LS_EQ_INT(ls_lora_start(), ESP_OK);
    LS_EQ_INT(rail_calls, 0);
    ls_lora_stop();
    keyboard_that_frees(BY_NOTHING);
    kb_fitted = false;
    LS_EQ_INT(ls_lora_start(), ESP_ERR_NOT_FOUND);
    LS_EQ_INT(rail_calls, 0);
}
