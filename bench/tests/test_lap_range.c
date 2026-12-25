/* API 2.21, lap_range_*: permission, one app at a time, what comes back and
 * that closing an app gives the radio back, over a made-up other board
 * (bench/shims/ls_range_sim.c). */
#include "ls_lap_api.h"
#include "ls_lap_range.h"
#include "ls_lap_radio.h"
#include "ls_lap_sys.h"
#include "ls_lap_net.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t now = 1000;
static uint32_t ms(void) { return now; }
extern uint32_t (*ls_lap_api_host_clock)(void);
static unsigned checks;
#define OK(x) do { assert(x); checks++; } while (0)

static void begin(const char *id, unsigned caps)
{
    ls_lap_api_begin(id, 1, 0);
    ls_lap_sys_begin();
    lap_app_t a = { .api_major = LAP_API_MAJOR, .api_minor = LAP_API_MINOR, .flags = (uint8_t)caps };
    snprintf(a.id, sizeof(a.id), "%s", id);
    ls_lap_radio_begin(&a);
    ls_lap_net_begin(false);
    ls_lap_api_callback(true);
}
static void end(void)
{
    ls_lap_api_callback(false);
    ls_lap_sys_end();
    ls_lap_sys_service();
    ls_lap_api_cleanup();
}
static void run(unsigned t)
{
    ls_lap_api_callback(false);
    for (unsigned i = 0; i < t; i += 10) { now += 10; ls_lap_range_service(); }
    ls_lap_api_callback(true);
}

int main(void)
{
    ls_lap_api_host_clock = ms;
    lap_range_status_t st;
    lap_range_config_t c = { .pair = 3, .ask_ms = 100, .dbm = 10 };
    OK(lap_range_start(&c) == LAP_RX_EINVAL);                           /* not from outside a callback */
    begin("nocap", LAP_CAP_RADIO_RX);
    OK(lap_range_start(&c) == LAP_RX_EACCES);                           /* it sends, so receiving is not enough */
    end();

    begin("far", LAP_CAP_RADIO_TX);
    lap_range_config_t bad[] = { c, c, c, c, c };
    bad[0].dbm = 23; bad[1].dbm = -10; bad[2].far = 2; bad[3].ask_ms = 49; bad[4].ask_ms = 60001;
    for (int i = 0; i < 5; i++) OK(lap_range_start(&bad[i]) == LAP_RX_EINVAL);
    OK(!lap_range_status(&st) && st.size == sizeof(st) && st.state == LAP_RANGE_OFF && st.can && !st.error);
    OK(lap_range_start(&c) == LAP_RX_OPENING && lap_range_start(&c) == LAP_RX_EBUSY);
    now += 4000;                                                        /* the app has been open for a while */
    run(3000);
    OK(!lap_range_status(&st) && st.state == LAP_RANGE_ON);
    OK(st.asked >= 25 && st.asked <= 40 && st.measured <= st.asked && st.measured + 4 > st.asked && st.answered > 5 && st.answered_age_ms < 1000);
    lap_range_hit_t *h = ls_lap_calloc(64, sizeof(*h));
    const int n = lap_range_read(h, 64);
    OK(n > 20 && n <= 32);
    float sum = 0;
    for (int i = 0; i < n; i++) { sum += h[i].m; OK(!i || h[i].ms >= h[i - 1].ms); }
    OK(h[n - 1].ms <= lap_millis() && lap_millis() - h[n - 1].ms < 400);        /* on the app's own clock */
    OK(fabsf(sum / (float)n + 5.2f) < 1.0f);                            /* beside us, counted from the pair's zero */
    OK(lap_range_read(h, 64) == 0 && lap_range_read(h, 0) == LAP_RX_EINVAL && lap_range_read(NULL, 4) == LAP_RX_EINVAL);
    run(8000);
    OK(lap_range_read(h, 64) == 32);                                    /* a slow reader gets the newest 32 */
    lap_range_stop();
    run(20);
    OK(!lap_range_status(&st) && st.state == LAP_RANGE_OFF && st.measured > 32);
    c.ask_ms = 0;
    OK(lap_range_start(&c) == LAP_RX_OPENING);                          /* only answers */
    run(2000);
    OK(!lap_range_status(&st) && !st.asked && st.answered > 3);
    end();

    begin("next", LAP_CAP_RADIO_TX);                                    /* the closed app let go */
    OK(!lap_range_status(&st) && st.state == LAP_RANGE_OFF && !st.answered);
    putenv("LSSIM_RANGE=busy");
    OK(lap_range_start(&c) == LAP_RX_OPENING);
    run(20);
    OK(!lap_range_status(&st) && st.state == LAP_RANGE_OFF && st.error == LAP_RX_EBUSY);
    putenv("LSSIM_RANGE=none");
    OK(lap_range_start(&c) == LAP_RX_EUNSUPPORTED && !lap_range_status(&st) && !st.can);
    end();
    printf("test_lap_range: %u checks\n", checks);
    return 0;
}
