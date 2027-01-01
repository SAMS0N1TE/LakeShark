/* TIMER and SENTRY run in the background and SENTRY has the RTL-SDR: every
   other app hears its name from lap_radio_list, SENTRY itself does not, and
   RADIOS' STOP ends SENTRY and leaves TIMER alone. */
#include "ls_lap_api.h"
#include "ls_lap_sys.h"
#include "ls_lap_radio.h"
#include "ls_lap_service.h"
#include "ls_radios_stop.h"
#include "ls_app.h"
#include "radio_endpoint.h"
#include "lap_rxwhy.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* what ls_radios_stop.c wants of a board */
const ls_app_t *ls_app_at(int i) { (void)i; return NULL; }
void ls_app_open(int i) { (void)i; }
void ls_tui_radio_want(const char *id) { (void)id; }
static bool tcp_stopped;
void rtltcp_stop(void) { tcp_stopped = true; }
static bool leased;
ls_radio_err_t ls_radio_endpoint_get(const char *id, ls_radio_endpoint_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->present = true; out->leased = leased && !strcmp(id, LS_RADIO_ENDPOINT_RTL_USB);
    if (out->leased) snprintf(out->owner, sizeof(out->owner), "lap");
    return LS_RADIO_OK;
}

static const char *page;                        /* a firmware page that has the RTL-SDR */
static int list(lap_radio_info_t *r, int max)
{
    assert(max >= 3);
    r[0] = (lap_radio_info_t){ .name = "RTL-SDR", .kind = LAP_RADIO_KIND_RTL, .features = LAP_RXF_IQ | LAP_RXF_SPECTRUM | LAP_RXF_RATE, .present = true,
                               .min_hz = 24000000, .max_hz = 1766000000, .min_rate = 48000, .max_rate = 2400000 };
    r[1] = (lap_radio_info_t){ .name = "LR2021", .kind = LAP_RADIO_KIND_LR2021, .features = LAP_RXF_IQ | LAP_RXF_SPECTRUM, .present = true,
                               .min_hz = 150000000, .max_hz = 2500000000u, .min_rate = 125000, .max_rate = 125000 };
    r[2] = (lap_radio_info_t){ .name = "MIX-RF CC1101", .kind = LAP_RADIO_KIND_MIXRF, .present = true, .why = "edge capture; no I/Q" };
    if (page) { r[0].busy = true; snprintf(r[0].why, sizeof(r[0].why), "in use by %s", page); }
    return 3;
}
static int open_(int radio, const lap_rx_config_t *c, ls_lap_rx_actual_t *a) { (void)radio; a->center_hz = c->center_hz; a->rate_hz = c->rate_hz; leased = true; return 0; }
static int poll_(ls_lap_rx_actual_t *a) { (void)a; return 0; }
static void close_(void) { leased = false; }
static const ls_lap_rx_backend_t RADIOS = { .list = list, .open = open_, .poll = poll_, .close = close_ };

static uint32_t now;
static uint32_t ms(void) { return now; }
extern uint32_t (*ls_lap_api_host_clock)(void);
static void tick(void) {}
static void work(void) { ls_lap_api_callback(false); for (int i = 0; i < 4; i++) { ls_lap_radio_service(); now += 20; } ls_lap_api_callback(true); }
static void begin(ls_lap_instance_t *in, const char *id, const char *name, bool service)
{
    ls_lap_api_callback(false);
    assert(ls_lap_instance_select(in));
    ls_lap_api_begin(id, 1, 0); ls_lap_sys_begin();
    lap_app_t a = { .api_major = 2, .api_minor = 6, .flags = LAP_CAP_SERVICE | LAP_CAP_RADIO_RX };
    snprintf(a.id, sizeof(a.id), "%s", id); snprintf(a.name, sizeof(a.name), "%s", name);
    ls_lap_radio_begin(&a);
    ls_lap_api_callback(true);
    if (!service) return;
    lap_service_t s = { .tick = tick, .period_ms = 50 };
    assert(!lap_service_start(&s));
    ls_lap_service_set_shown(false);
}
static void to(ls_lap_instance_t *in) { ls_lap_api_callback(false); assert(ls_lap_instance_select(in)); ls_lap_api_callback(true); }
static bool wants_stop(ls_lap_instance_t *in) { to(in); return ls_lap_service_take_stop(); }

int main(void)
{
    ls_lap_api_host_clock = ms;
    ls_lap_radio_set_backend(&RADIOS);
    ls_lap_instance_t *front = ls_lap_instance_current(), *timer = ls_lap_instance_new(), *sentry = ls_lap_instance_new();
    assert(timer && sentry);
    begin(timer, "timer", "TIMER", true);
    begin(sentry, "sentry", "SENTRY", true);
    lap_radio_info_t r[LAP_RADIOS_MAX];
    lap_radio_list(r, LAP_RADIOS_MAX); work();
    lap_rx_config_t c = { 433920000, 250000, LAP_GAIN_AUTO, 0 };
    char t[96];
    const char *app = NULL;
    assert(ls_radios_who("rtltcp", &app) && !strcmp(app, "RTL_TCP"));
    assert(ls_radios_stop("rtltcp", &app) && tcp_stopped);

    /* nobody yet */
    begin(front, "morse", "MORSE", false);
    assert(lap_radio_list(r, LAP_RADIOS_MAX) == 3 && !r[0].busy && !r[0].why[0] && !r[1].why[0]);
    assert(!lap_rx_holder(0, t, sizeof(t)));
    assert(!ls_radios_who("lap", &app));

    to(sentry);
    const int h = lap_rx_open(0, &c);
    assert(h > 0); work(); assert(lap_rx_state(h) == LAP_RX_RUNNING);
    assert(lap_radio_list(r, LAP_RADIOS_MAX) == 3 && !r[0].busy && !r[0].why[0] && !r[1].why[0]);      /* it is its own */

    /* another app: by name, on the radio it has and on the one that has to wait */
    to(front);
    assert(lap_radio_list(r, LAP_RADIOS_MAX) == 3);
    assert(r[0].busy && !strcmp(r[0].why, "in use by SENTRY"));
    assert(!r[1].busy && !strcmp(r[1].why, "waits for SENTRY"));
    assert(!r[2].busy && !strcmp(r[2].why, "edge capture; no I/Q"));
    assert(lap_rx_holder(0, t, sizeof(t)) && !strcmp(t, "SENTRY"));
    lap_radio_info2_t two;
    assert(!lap_radio_info2(0, &two, sizeof(two)) && two.busy && !strcmp(two.owner, "SENTRY"));
    c.rate_hz = 125000;
    const int m = lap_rx_open(1, &c);
    assert(m > 0); work(); assert(lap_rx_state(m) == LAP_RX_EBUSY);
    assert(!strcmp(lap_rx_why(t, sizeof(t), LAP_RX_EBUSY, 1), "SENTRY is receiving. Stop it there first."));
    assert(!strcmp(lap_rx_why(t, sizeof(t), LAP_RX_EBUSY, 0), "SENTRY is using the RTL-SDR. Stop it there first."));
    assert(!strcmp(lap_rx_why(t, 40, LAP_RX_EBUSY, 0), "SENTRY is using the RTL-SDR."));
    lap_rx_close(m); work();

    /* STOP: SENTRY and not the first one that runs */
    char name[24];
    assert(ls_radios_holder(LS_RADIO_ENDPOINT_RTL_USB, name, sizeof(name)) && !strcmp(name, "SENTRY"));
    assert(ls_radios_stop("lap", &app) && !strcmp(app, "SENTRY"));
    assert(!wants_stop(timer) && wants_stop(sentry));
    lap_rx_close(h); work();

    /* free again; then a firmware page, where another radio would do */
    to(front); page = "FM";
    work(); lap_radio_list(r, LAP_RADIOS_MAX);
    for (int i = 0; i < 80 && !r[0].busy; i++) { work(); lap_radio_list(r, LAP_RADIOS_MAX); }
    assert(r[0].busy && !strcmp(r[0].why, "in use by FM") && !r[1].why[0]);
    assert(!strcmp(lap_rx_why(t, sizeof(t), LAP_RX_EBUSY, 0), "FM is using the RTL-SDR. Stop it there, or pick another radio."));

    /* every other error: words, a way out, no number that says nothing */
    static const int E[] = { LAP_RX_EINVAL, LAP_RX_EACCES, LAP_RX_EBUSY, LAP_RX_EAGAIN, LAP_RX_ENODEV, LAP_RX_EUNSUPPORTED, LAP_RX_EIO, LAP_RX_ERANGE, LAP_RX_ENOMEM, -77 };
    for (int k = -1; k < 3; k++)
        for (size_t i = 0; i < sizeof(E) / sizeof(E[0]); i++) {
            lap_rx_why(t, sizeof(t), E[i], k);
            printf("%2d %3d  %s\n", k, E[i], t);
            assert(t[0] >= 'A' && t[0] <= 'Z' && t[strlen(t) - 1] == '.' && !strchr(t, '-') == !(strstr(t, "RTL-SDR") || strstr(t, "MIX-RF")));
        }
    puts("test_radio_holder: ok");
    return 0;
}
