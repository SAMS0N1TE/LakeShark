/* API 2.18, lap_hear_* and lap_heard: permission, who may listen and when it
 * stops, over made-up senders (bench/shims/ls_heard_sim.c). */
#include "ls_lap_api.h"
#include "ls_lap_heard.h"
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
    for (unsigned i = 0; i < t; i += 50) { now += 50; ls_lap_heard_service(); }
    ls_lap_api_callback(true);
}
static int sim_on(void) { bool b; return exp_heard_api.state(0, &b, NULL, 0); }

int main(void)
{
    ls_lap_api_host_clock = ms;
    lap_hear_status_t st;
    OK(lap_hear_start(LAP_HEAR_SENSORS) == LAP_RX_EINVAL);              /* not from outside a callback */
    begin("nocap", 0);
    OK(lap_hear_start(LAP_HEAR_SENSORS) == LAP_RX_EACCES && lap_hear_status(&st) == LAP_RX_EACCES);
    end();

    begin("ears", LAP_CAP_RADIO_RX);
    enum { WIDE = sizeof(lap_heard_t) + 16 };                           /* a later firmware's longer record */
    char *room = ls_lap_calloc(LAP_HEARD_MAX, WIDE);
    lap_heard_t *h = (lap_heard_t *)room;
    OK(lap_heard(0, h, 8, sizeof(*h)) == 0);
    OK(lap_hear_start(0) == LAP_RX_EINVAL && lap_hear_start(LAP_HEAR_KINDS) == LAP_RX_EINVAL);
    OK(lap_heard(0, h, 0, sizeof(*h)) == LAP_RX_EINVAL && lap_heard(0, h, 8, sizeof(*h) - 8) == LAP_RX_EINVAL &&
       lap_heard(0, h, 8, sizeof(*h) + 4) == LAP_RX_EINVAL && lap_heard(LAP_HEAR_KINDS, h, 8, sizeof(*h)) == LAP_RX_EINVAL);
    OK(lap_heard(0, (lap_heard_t *)8, 8, sizeof(*h)) == LAP_RX_EINVAL);

    /* Asked, then on once the worker has been round. */
    OK(lap_hear_start(LAP_HEAR_SENSORS) == LAP_RX_OPENING && sim_on() == 0);
    OK(lap_hear_status(&st) == 0 && st.starting && st.mine && st.what == LAP_HEAR_SENSORS);
    run(10000);
    OK(sim_on() == LAP_HEAR_SENSORS && lap_hear_status(&st) == 0 && !st.starting && st.mine && !strncmp(st.text, "running", 7));
    int n = lap_heard(LAP_HEAR_SENSORS, h, LAP_HEARD_MAX, WIDE);
    OK(n == 4);
    for (int i = 0; i < n; i++) {
        const lap_heard_t *r = (const lap_heard_t *)(room + i * WIDE);
        OK(r->what == LAP_HEAR_SENSORS && r->id[0] && r->count > 0 && r->has & LAP_HEARD_LEVEL && r->level_dbm < 0);
        OK(!(r->has & LAP_HEARD_TEMP) == (r->temp_c == 0) && !(r->has & LAP_HEARD_PLACE) && r->lat == 0);
    }
    OK(lap_heard(LAP_HEAR_SENSORS, h, 2, sizeof(*h)) == 2 && lap_heard(LAP_HEAR_COLLARS, h, 8, sizeof(*h)) == 0);

    /* Another kind: the first one's list stays and grows old. */
    OK(lap_hear_start(LAP_HEAR_COLLARS) == LAP_RX_OPENING);
    run(5000);
    OK(sim_on() == LAP_HEAR_COLLARS && lap_heard(0, h, LAP_HEARD_MAX, sizeof(*h)) == 6);
    OK(h[0].what == LAP_HEAR_SENSORS && h[0].age_ms >= 4900 && h[5].what == LAP_HEAR_COLLARS && h[5].has & LAP_HEARD_PLACE);

    /* The owner starts one of his own on EXPERIMENTS: it is his. */
    exp_heard_api.start(LAP_HEAR_LORA);
    OK(lap_hear_status(&st) == 0 && st.what == LAP_HEAR_LORA && !st.mine);
    OK(lap_hear_start(LAP_HEAR_SONDES) == LAP_RX_EBUSY);
    lap_hear_stop(); run(100);
    OK(sim_on() == LAP_HEAR_LORA);
    exp_heard_api.stop();
    OK(lap_hear_start(LAP_HEAR_SONDES) == LAP_RX_OPENING);
    run(100);
    OK(sim_on() == LAP_HEAR_SONDES);
    lap_hear_stop(); run(100);
    OK(sim_on() == 0 && lap_hear_status(&st) == 0 && !st.what && !st.mine);

    /* Closing the app stops what it started, also before the worker began it. */
    OK(lap_hear_start(LAP_HEAR_UAT) == LAP_RX_OPENING); run(100);
    OK(sim_on() == LAP_HEAR_UAT);
    ls_lap_free(room);
    end();
    OK(sim_on() == 0);
    begin("quick", LAP_CAP_RADIO_RX);
    OK(lap_hear_start(LAP_HEAR_UAT) == LAP_RX_OPENING);
    end(); begin("next", LAP_CAP_RADIO_RX); run(200);
    OK(sim_on() == 0 && lap_hear_status(&st) == 0 && !st.mine);
    end();

    /* A board without the module, and one whose owner is busy with something apps do not have. */
#ifdef _WIN32
#define SET(v) _putenv("LSSIM_HEARD=" v)
#else
#define SET(v) setenv("LSSIM_HEARD", v, 1)
#endif
    SET("busy");
    begin("late", LAP_CAP_RADIO_RX);
    OK(lap_hear_start(LAP_HEAR_UAT) == LAP_RX_EBUSY && lap_hear_status(&st) == 0 && !st.what && strstr(st.text, "EXPERIMENTS"));
    SET("none");
    OK(lap_hear_start(LAP_HEAR_UAT) == LAP_RX_OPENING); run(100);
    OK(lap_hear_status(&st) == LAP_RX_EUNSUPPORTED && !st.mine && !st.starting && strstr(st.text, "cannot"));
    end();
    printf("test_lap_heard: %u checks\n", checks);
    return 0;
}
