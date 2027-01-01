#include <assert.h>
#include <stdio.h>
#include "ls_radio_borrow.h"
#include "ls_radio_borrow_rules.h"
#include "radio_endpoint.h"
#include "rec_state.h"

static const char *owner, *mode;
static bool held, watching, saving, transmitting;
static int starts, screen;

void ls_tui_radio_wake(void) {}
int ls_tui_screen_current(void) { return screen; }
const char *ls_tui_screen_name(int index) { (void)index; return "HOME"; }
void ls_tui_radio_borrow_mode(const char *target, bool active) { mode = target; held = active; }
bool ls_lora_is_transmitting(void) { return transmitting; }
void rec_get_hub_status(rec_hub_status_t *out) { memset(out, 0, sizeof(*out)); }
bool rec_save_busy(void) { return saving; }
bool rec_watch_iq_status(char *out, size_t n) { (void)out; (void)n; return false; }
bool rec_watch_enabled(void) { return watching; }
bool rec_watch_enable(bool on) { watching = on; return true; }
void rec_disarm_only(void) {}
void rec_arm_request(void) { starts++; }
bool ls_rfs_borrow_dfs(unsigned who, bool take) { (void)who; (void)take; return true; }
void ls_dfs_suspend_owner(const char *who) { (void)who; }
void ls_dfs_restore_owner(bool resume) { (void)resume; }

ls_radio_err_t ls_radio_endpoint_try_get(const char *id, ls_radio_endpoint_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->present = !strcmp(id, LS_RADIO_ENDPOINT_RTL_USB);
    if (out->present && owner) {
        out->leased = true;
        snprintf(out->owner, sizeof(out->owner), "%s", owner);
    }
    return LS_RADIO_OK;
}

static void handoff(void)
{
    const char *id = LS_RADIO_ENDPOINT_RTL_USB;
    owner = "rec";
    watching = true;
    assert(ls_radio_borrow(id, LS_BORROW_FALLS, LS_BORROW_DIRECT) == LS_BORROW_PENDING);
    assert(ls_radio_borrow_tick() && held && !mode && !watching);
    assert(ls_radio_borrow(id, LS_BORROW_FALLS, LS_BORROW_DIRECT) == LS_BORROW_PENDING);
    owner = NULL;
    assert(!ls_radio_borrow_tick());
    assert(ls_radio_borrow(id, LS_BORROW_FALLS, LS_BORROW_DIRECT) == LS_BORROW_READY);

    owner = "falls";
    assert(ls_radio_borrow(id, LS_BORROW_DIGI, LS_BORROW_FM) == LS_BORROW_PENDING);
    ls_radio_borrow_leave(LS_BORROW_FALLS);
    assert(ls_radio_borrow_tick() && !watching && !mode);
    owner = NULL;
    assert(!ls_radio_borrow_tick() && held && !strcmp(mode, "FM"));
    assert(ls_radio_borrow(id, LS_BORROW_DIGI, LS_BORROW_FM) == LS_BORROW_READY);

    ls_radio_borrow_leave(LS_BORROW_DIGI);
    owner = "fm";
    assert(ls_radio_borrow_tick() && held && !mode && !watching);
    owner = NULL;
    assert(!ls_radio_borrow_tick() && !held && watching && starts == 1);

    owner = "rec";
    assert(ls_radio_borrow(id, LS_BORROW_CATCH, LS_BORROW_DIRECT) == LS_BORROW_PENDING);
    saving = true;
    assert(!ls_radio_borrow_tick() && !held && watching);
    assert(ls_radio_borrow(id, LS_BORROW_CATCH, LS_BORROW_DIRECT) == LS_BORROW_BUSY);
    saving = false;
    transmitting = true;
    assert(!ls_radio_borrow_tick() && !held && watching);
    transmitting = false;
    assert(ls_radio_borrow_tick() && held && !watching);
    ls_radio_borrow_receiver_changed();
    ls_radio_borrow_leave(LS_BORROW_CATCH);
    assert(!ls_radio_borrow_tick() && !held && !watching && starts == 1);
}

int main(void)
{
    assert(ls_borrow_decide(LS_BORROW_FREE, false, false) == LS_BORROW_USE);
    assert(ls_borrow_decide(LS_BORROW_RECEIVER, false, false) == LS_BORROW_SUSPEND);
    assert(ls_borrow_decide(LS_BORROW_RECEIVER, true, false) == LS_BORROW_USE);
    assert(ls_borrow_decide(LS_BORROW_RECEIVER, true, true) == LS_BORROW_DENY);
    assert(ls_borrow_decide(LS_BORROW_SURVEY, false, false) == LS_BORROW_SUSPEND);
    assert(ls_borrow_decide(LS_BORROW_FINDER, false, false) == LS_BORROW_SUSPEND);
    assert(ls_borrow_decide(LS_BORROW_CLOSING, false, false) == LS_BORROW_WAIT);
    assert(ls_borrow_decide(LS_BORROW_OTHER, false, false) == LS_BORROW_DENY);
    assert(ls_borrow_owner("rec") == LS_BORROW_RECEIVER);
    assert(ls_borrow_owner("rfsurvey") == LS_BORROW_SURVEY);
    assert(ls_borrow_owner("fox-hunt") == LS_BORROW_FINDER);
    assert(ls_borrow_owner("falls") == LS_BORROW_CLOSING);
    assert(ls_borrow_owner("rtltcp") == LS_BORROW_OTHER);
    assert(ls_borrow_owner("fm-record") == LS_BORROW_OTHER);
    assert(ls_borrow_owner("tx") == LS_BORROW_OTHER);
    handoff();
    return 0;
}
