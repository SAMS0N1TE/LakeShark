/* See ls_lap_heard.h. Receive only; one listener for the whole board, the
 * same EXPERIMENTS has, so an app never takes it from the owner. */
#include "ls_lap_heard.h"
#include "ls_lap_api.h"
#include "ls_lap_context.h"
#include "ls_lap_radio.h"
#include "ls_mod.h"
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(lap_heard_t) == 152 && sizeof(lap_hear_status_t) == 56, "lap_heard_* is app ABI");
extern const exp_heard_api_t exp_heard_api __attribute__((weak));

#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#if defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES && __has_include("ls_mod_config.h")
#include "ls_mod_config.h"
#endif
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static void lk(void) { portENTER_CRITICAL(&mux); }
static void ulk(void) { portEXIT_CRITICAL(&mux); }
#else
static void lk(void) {}
static void ulk(void) {}
#endif

/* With load, reads the module from storage: the worker only. */
static const exp_heard_api_t *api(bool load)
{
#ifdef LS_MOD_HAS_EXPERIMENTS
    return ls_mod_sym("experiments", "exp_heard_api", load);
#else
    (void)load;
    return &exp_heard_api;
#endif
}

static struct {
    int slot;                   /* whose, -1 nobody's */
    int what;                   /* asked for, 0 to stop */
    unsigned seq;
    int ended;                  /* why it is not running: 0 or a LAP_RX_E* */
} want = { .slot = -1 };
static struct { unsigned seq; int what; } run;          /* what the worker last did */
static void (*wake_io)(void);
void ls_lap_heard_set_wake(void (*wake)(void)) { wake_io = wake; }
bool ls_lap_heard_wanted(void) { return want.slot >= 0 && want.seq != run.seq; }
static bool may(void) { return ls_lap_granted() & LAP_CAP_RADIO_RX; }

int lap_hear_start(int what)
{
    if (!ls_lap_api_inside() || what < LAP_HEAR_SENSORS || what >= LAP_HEAR_KINDS) return LAP_RX_EINVAL;
    if (!may()) return LAP_RX_EACCES;
    const int me = (int)ls_lap_context_index();
    const exp_heard_api_t *a = api(false);
    bool busy = false;
    const int runs = a ? a->state(0, &busy, NULL, 0) : 0;
    int rc = LAP_RX_OPENING;
    lk();
    const bool mine = want.slot == me;
    if (want.slot >= 0 && !mine && want.what) rc = LAP_RX_EBUSY;             /* another app's service */
    else if (runs && !(mine && runs == run.what)) rc = LAP_RX_EBUSY;         /* the owner's, on EXPERIMENTS */
    else { want.slot = me; want.what = what; want.ended = 0; want.seq++; }
    ulk();
    if (!rc && wake_io) wake_io();
    return rc;
}

void lap_hear_stop(void)
{
    if (!ls_lap_api_inside()) return;
    lk();
    const bool mine = want.slot == (int)ls_lap_context_index() && want.what;
    if (mine) { want.what = 0; want.seq++; }
    ulk();
    if (mine && wake_io) wake_io();
}

/* Only what this app started, and only while it still runs. */
static void let_go(int what)
{
    const exp_heard_api_t *a = what ? api(false) : NULL;
    bool busy;
    if (a && a->state(0, &busy, NULL, 0) == what) a->stop();
}

void ls_lap_heard_end(void)
{
    lk();
    const bool mine = want.slot == (int)ls_lap_context_index();
    const int what = mine ? run.what : 0;
    if (mine) { want.slot = -1; want.what = 0; run.what = 0; run.seq = ++want.seq; }
    ulk();
    let_go(what);
}

bool ls_lap_heard_service(void)
{
    lk();
    const bool mine = want.slot == (int)ls_lap_context_index();
    const int what = want.what, was = run.what;
    const unsigned seq = want.seq;
    ulk();
    if (!mine || seq == run.seq) return false;
    int ended = 0;
    if (!what) let_go(was);
    else {
        const exp_heard_api_t *a = api(true);
        ended = !a ? LAP_RX_ENODEV : a->start(what) ? 0 : LAP_RX_EUNSUPPORTED;
    }
    lk();
    /* Closed while the module was read: nobody is left to stop it. */
    const bool gone = want.slot != (int)ls_lap_context_index();
    if (!gone) {
        run.seq = seq; run.what = ended ? 0 : what;
        if (want.seq == seq) want.ended = ended;
    }
    ulk();
    if (gone && what && !ended) let_go(what);
    return false;
}

int lap_hear_status(lap_hear_status_t *out)
{
    if (!ls_lap_api_inside() || !ls_lap_api_readable(out, sizeof(*out))) return LAP_RX_EINVAL;
    if (!may()) return LAP_RX_EACCES;
    const exp_heard_api_t *a = api(false);
    lk();
    const bool mine = want.slot == (int)ls_lap_context_index();
    const int what = mine ? want.what : 0, ended = mine ? want.ended : 0;
    const bool waits = mine && want.seq != run.seq;
    ulk();
    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out); out->version = 1;
    bool busy = false;
    const int runs = a ? a->state(what, &busy, out->text, sizeof(out->text)) : 0;
    out->what = (uint8_t)(waits ? what : runs > 0 ? runs : 0);
    out->mine = mine && what && (waits || runs == what);
    out->starting = waits || (busy && runs == what && what);
    if (ended == LAP_RX_ENODEV) snprintf(out->text, sizeof(out->text), "EXPERIMENTS is not on this board yet");
    else if (ended) snprintf(out->text, sizeof(out->text), "This board cannot listen for that");
    else if (runs < 0) snprintf(out->text, sizeof(out->text), "EXPERIMENTS is using the radio");
    else if (waits && !a) snprintf(out->text, sizeof(out->text), "starting");
    return ended ? ended : 0;
}

int lap_heard(int what, lap_heard_t *out, int max, size_t size)
{
    if (!ls_lap_api_inside() || max <= 0 || size < sizeof(lap_heard_t) || size > 1024 || size % 8 || what < 0 || what >= LAP_HEAR_KINDS)
        return LAP_RX_EINVAL;
    if (max > LAP_HEARD_MAX) max = LAP_HEARD_MAX;
    if (!ls_lap_api_readable(out, size * (size_t)max)) return LAP_RX_EINVAL;
    if (!may()) return LAP_RX_EACCES;
    const exp_heard_api_t *a = api(false);
    return a ? a->list(what, out, max, size) : 0;
}
