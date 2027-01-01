#include "ls_radio_borrow.h"

#if defined(ESP_PLATFORM) || defined(LS_RADIO_BORROW_TEST)
#include <stdatomic.h>
#include <string.h>
#include "esp_attr.h"
#include "ls_radio_borrow_rules.h"
#include "ls_tui_screen.h"
#include "ls_df_sources.h"
#include "ls_rfs_run.h"
#include "radio_endpoint.h"
#include "rec_state.h"
#include "rec_watch.h"
#include "ls_lora.h"

bool call_archive_busy(void) __attribute__((weak));

void ls_tui_radio_wake(void);

/* One foreground request. The sequence distinguishes leaving and reopening
   the same app while a stop is still completing on the receiver worker. */
enum { WHO_MASK = 15, MODE_SHIFT = 4, MODE_MASK = 7, HACKRF = 128, SEQ = 256 };
static atomic_uint s_request, s_answer, s_status, s_endpoint, s_cancelled, s_receiver_epoch;
static atomic_int s_tune_screen;
static unsigned s_applied;
static bool s_mode_held;
static bool s_watch_paused, s_find_paused;
static unsigned s_watch_epoch, s_find_epoch;
static bool s_survey_paused;
static const char *s_return_endpoint;

static const char *const MODES[] = { NULL, "FM", "P25", "REC", "ADS-B" };
static const char *const OWNERS[] = { NULL, "fm", "p25", "rec", "adsb" };

static const char *endpoint_of(unsigned request)
{
    return request & HACKRF ? LS_RADIO_ENDPOINT_HACKRF_USB : LS_RADIO_ENDPOINT_RTL_USB;
}

ls_borrow_result_t ls_radio_borrow(const char *endpoint, ls_borrower_t who, ls_borrow_mode_t mode)
{
    if (!endpoint || (unsigned)who < LS_BORROW_FALLS || (unsigned)who > LS_BORROW_TUNE ||
        (unsigned)mode > LS_BORROW_ADSB) return LS_BORROW_BUSY;
    unsigned order = who | (mode << MODE_SHIFT);
    if (!strcmp(endpoint, LS_RADIO_ENDPOINT_HACKRF_USB)) order |= HACKRF;
    else if (strcmp(endpoint, LS_RADIO_ENDPOINT_RTL_USB)) return LS_BORROW_BUSY;
    unsigned request = atomic_load(&s_request);
    while ((request & (SEQ - 1)) != order) {
        if (who == LS_BORROW_TCP && (request & WHO_MASK)) return LS_BORROW_BUSY;
        const unsigned next = ((request & ~(SEQ - 1)) + SEQ) | order;
        if (atomic_compare_exchange_weak(&s_request, &request, next)) {
            ls_tui_radio_wake();
            return LS_BORROW_PENDING;
        }
    }
    return atomic_load(&s_answer) == request ? atomic_load(&s_status) : LS_BORROW_PENDING;
}

void ls_radio_borrow_leave(ls_borrower_t who)
{
    unsigned request = atomic_load(&s_request);
    while ((request & WHO_MASK) == who) {
        const unsigned next = (request & ~(SEQ - 1)) + SEQ;
        if (atomic_compare_exchange_weak(&s_request, &request, next)) {
            ls_tui_radio_wake();
            return;
        }
    }
}

bool ls_radio_borrow_active(ls_borrower_t who)
{
    const unsigned request = atomic_load(&s_request);
    return (request & WHO_MASK) == who && request != atomic_load(&s_cancelled);
}

void ls_radio_borrow_receiver_changed(void)
{
    atomic_fetch_add(&s_receiver_epoch, 1);
    atomic_store(&s_cancelled, atomic_load(&s_request));
    atomic_store(&s_endpoint, 0);
}

void ls_radio_borrow_tune(const char *endpoint, ls_borrow_mode_t mode, int screen)
{
    atomic_store(&s_tune_screen, screen);
    (void)ls_radio_borrow(endpoint, LS_BORROW_TUNE, mode);
}

const char *ls_radio_borrow_endpoint(ls_rsel_job_t job)
{
    const unsigned request = atomic_load(&s_endpoint);
    switch ((request >> MODE_SHIFT) & MODE_MASK) {
    case LS_BORROW_FM:
        if (job == LS_RSEL_FM || job == LS_RSEL_PAGER || job == LS_RSEL_ACARS) return endpoint_of(request);
        break;
    case LS_BORROW_P25: if (job == LS_RSEL_P25) return endpoint_of(request); break;
    case LS_BORROW_REC: if (job == LS_RSEL_SUBGHZ_READ) return endpoint_of(request); break;
    case LS_BORROW_ADSB: if (job == LS_RSEL_ADSB) return endpoint_of(request); break;
    }
    return NULL;
}

static bool recording(void)
{
    rec_hub_status_t rec;
    rec_get_hub_status(&rec);
    return rec_save_busy() || rec_watch_iq_status(NULL, 0) ||
           (call_archive_busy && call_archive_busy()) || (!rec_watch_enabled() &&
           (rec.phase == REC_ARMED || rec.phase == REC_CAPTURING));
}

bool ls_radio_borrow_protected(const char *owner)
{
    return ls_borrow_owner(owner) == LS_BORROW_RECEIVER && (recording() || ls_lora_is_transmitting());
}

static bool receiver_visible(void)
{
    const char *screen = ls_tui_screen_name(ls_tui_screen_current());
    return screen && (!strcmp(screen, "RECEIVER") || !strcmp(screen, "RADIO") ||
                      !strcmp(screen, "P25") || !strcmp(screen, "ADSB") ||
                      !strcmp(screen, "REC") || !strcmp(screen, "RF SURVEY"));
}

static void answer(unsigned request, ls_borrow_result_t result)
{
    atomic_store(&s_status, result);
    atomic_store(&s_answer, request);
}

static void hold_mode(const char *target, const char *endpoint)
{
    s_mode_held = true;
    s_return_endpoint = endpoint;
    ls_tui_radio_borrow_mode(target, true);
}

bool ls_radio_borrow_tick(void)
{
    unsigned request = atomic_load(&s_request);
    if ((request & WHO_MASK) == LS_BORROW_TUNE && ls_tui_screen_current() != atomic_load(&s_tune_screen)) {
        ls_radio_borrow_leave(LS_BORROW_TUNE);
        request = atomic_load(&s_request);
    }
    const unsigned who = request & WHO_MASK;
    const bool cancelled = request == atomic_load(&s_cancelled);
    static EXT_RAM_BSS_ATTR ls_radio_endpoint_info_t info;
    if (!who || cancelled) {
        if ((s_mode_held || s_survey_paused || s_find_paused) && !cancelled && s_return_endpoint) {
            const ls_radio_err_t e = ls_radio_endpoint_try_get(s_return_endpoint, &info);
            const unsigned applied_mode = (s_applied >> MODE_SHIFT) & MODE_MASK;
            if (e == LS_RADIO_OK && info.leased && applied_mode &&
                !strcmp(info.owner, OWNERS[applied_mode])) {
                ls_tui_radio_borrow_mode(NULL, true);
                return true;
            }
            if (e == LS_RADIO_ERR_BUSY || (e == LS_RADIO_OK && info.leased &&
                (ls_borrow_owner(info.owner) == LS_BORROW_CLOSING ||
                 ls_borrow_owner(info.owner) == LS_BORROW_FINDER || !strcmp(info.owner, "rtltcp")))) return true;
        }
        if (s_mode_held) ls_tui_radio_borrow_mode(NULL, false);
        atomic_store(&s_endpoint, 0);
        s_mode_held = false;
        const unsigned epoch = atomic_load(&s_receiver_epoch);
        if (s_watch_paused && s_watch_epoch == epoch && rec_watch_enable(true)) rec_arm_request();
        s_watch_paused = false;
        if (s_find_paused) ls_dfs_restore_owner(s_find_epoch == epoch);
        s_find_paused = false;
        if (s_survey_paused) (void)ls_rfs_borrow_dfs(4, false);
        s_survey_paused = false;
        s_applied = 0;
        s_return_endpoint = NULL;
        if (who) answer(request, LS_BORROW_BUSY);
        return false;
    }
    if (s_applied == request) return false;
    const char *endpoint = endpoint_of(request);
    const ls_radio_err_t e = ls_radio_endpoint_try_get(endpoint, &info);
    if (e == LS_RADIO_ERR_BUSY) return true;
    if (e != LS_RADIO_OK || !info.present || info.paused) {
        answer(request, LS_BORROW_BUSY);
        return false;
    }
    const unsigned mode = (request >> MODE_SHIFT) & MODE_MASK;
    const ls_borrow_owner_t owner = ls_borrow_owner(info.leased ? info.owner : NULL);
    const bool same = info.leased && ((mode && !strcmp(OWNERS[mode], info.owner) &&
                      who != LS_BORROW_DIGI && who != LS_BORROW_METERS) ||
                      (who == LS_BORROW_FOX && !strcmp(info.owner, "fox-hunt")) ||
                      (who == LS_BORROW_COMPASS && !strcmp(info.owner, "compass-find")));
    const bool switches = !same && (mode || owner == LS_BORROW_RECEIVER);
    const bool protect = (switches && (recording() || ls_lora_is_transmitting())) ||
                         (who == LS_BORROW_TCP && receiver_visible() && info.leased);
    switch (ls_borrow_decide(owner, same, protect)) {
    case LS_BORROW_DENY: answer(request, LS_BORROW_BUSY); return false;
    case LS_BORROW_WAIT:
        if (mode) hold_mode(NULL, endpoint);
        return true;
    case LS_BORROW_SUSPEND:
        if (owner == LS_BORROW_SURVEY) {
            s_survey_paused = true;
            (void)ls_rfs_borrow_dfs(4, true);
            return true;
        }
        if (owner == LS_BORROW_FINDER) {
            if (!s_find_paused) s_find_epoch = atomic_load(&s_receiver_epoch);
            s_find_paused = true;
            ls_dfs_suspend_owner(info.owner);
            return true;
        }
        if (owner != LS_BORROW_RECEIVER) { answer(request, LS_BORROW_BUSY); return false; }
        if (!strcmp(info.owner, "rec") && rec_watch_enabled() && !s_watch_paused) {
            if (!rec_watch_enable(false)) return true;
            rec_disarm_only();
            s_watch_epoch = atomic_load(&s_receiver_epoch);
            s_watch_paused = true;
        }
        hold_mode(NULL, endpoint);
        return true;
    case LS_BORROW_USE:
        if (mode && !same) {
            const char *other = endpoint_of(request ^ HACKRF);
            const ls_radio_err_t got = ls_radio_endpoint_try_get(other, &info);
            if (got == LS_RADIO_ERR_BUSY) return true;
            if (got == LS_RADIO_OK && info.leased && !strcmp(info.owner, OWNERS[mode])) {
                hold_mode(NULL, other);
                return true;
            }
        }
        atomic_store(&s_endpoint, mode ? request : 0);
        s_return_endpoint = endpoint;
        if (mode || s_mode_held) hold_mode(MODES[mode], endpoint);
        s_applied = request;
        answer(request, LS_BORROW_READY);
        return false;
    }
    return false;
}
#endif
