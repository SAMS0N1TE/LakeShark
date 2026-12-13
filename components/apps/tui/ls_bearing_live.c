/* The bearing map's view of the board: the compass judged, the motion and
   the gestures stepped from the field worker's sensor samples, and a bench
   feed for the heading (brg head / brg turn) that every finder shows as SIM. */
#include "ls_bearing.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "ls_compass.h"
#include "ls_compass_live.h"
#include "ls_field.h"
#include "ls_textpack.h"
#ifdef ESP_PLATFORM
#include "ls_gauge.h"
#include "sdkconfig.h"
#endif

/* The bench feed is a developer verb: release images leave it out. */
#if !defined(ESP_PLATFORM) || CONFIG_LS_DEV_CONSOLE
#define BRG_FEED 1
#else
#define BRG_FEED 0
#endif

static ls_brg_motion_t s_mo;
static float s_last[3];
static float s_rate, s_rate_deg;
static int64_t s_rate_us;
static int64_t s_last_us;
#if BRG_FEED
static struct { bool on; float deg, dps; int64_t t0, until; } s_sim;
#endif

void ls_brg_live_begin(void) { ls_field_start(); ls_field_watch(true); }
void ls_brg_live_end(void) { ls_field_watch(false); }

void ls_brg_live(ls_brg_live_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    ls_field_sample_t p;
    ls_field_sample_snapshot(&p);
    const int64_t now = esp_timer_get_time();
    out->imu = p.imu_valid;

    ls_compass_reading_t r;
    ls_compass_live(&r);
    ls_brg_head_in_t in = {
        .imu = p.imu_valid, .valid = r.valid, .low_confidence = r.low_confidence,
        .calibrated = r.calibrated, .interference = r.interference, .learnt = r.learnt,
        .deg = r.true_valid ? r.true_deg : r.magnetic, .sigma = r.sigma_deg,
    };
#ifdef ESP_PLATFORM
    ls_gauge_t gauge;
    in.usb = ls_gauge_get(&gauge) && gauge.plugged;
#endif
    ls_brg_head_judge(&in, &out->head);
#if BRG_FEED
    if (s_sim.on && now > s_sim.until) s_sim.on = false;
    if (s_sim.on) {
        const float d = s_sim.deg + s_sim.dps * (float)(now - s_sim.t0) / 1e6f;
        out->head.state = LS_BRG_HEAD_SIM;
        out->head.deg = fmodf(fmodf(d, 360.0f) + 360.0f, 360.0f);
        out->head.sigma = 0;
        out->head.why = "SIM HEADING";
    }
#endif

    /* The turn rate from the heading over a second: the raw gyro carries a
       bias of several deg/s on these boards, enough to call a still board
       turning, and the heading's own jitter averages out over a second. */
    const bool usable = LS_BRG_HEAD_USABLE(out->head.state);
    if (!usable) s_rate_us = 0;
    else if (!s_rate_us) { s_rate_deg = out->head.deg; s_rate_us = now; }
    else if (now - s_rate_us >= 1000000) {
        const float d = fmodf(out->head.deg - s_rate_deg + 540.0f, 360.0f) - 180.0f;
        s_rate = d * 1e6f / (float)(now - s_rate_us);
        s_rate_deg = out->head.deg; s_rate_us = now;
    }
    if (p.imu_valid) {
        /* Screen axes, turned to the edge that is up in the picture now, as
           lap_motion gives them. */
        float a[3];
        ls_compass_gravity(&p.imu, a);
        int ux = 0, uy = 1;
        ls_compass_view_up(&ux, &uy);
        const float s[3] = { a[0] * uy - a[1] * ux, a[0] * ux + a[1] * uy, a[2] };
        const float v[3] = { p.imu.ax, p.imu.ay, p.imu.az };
        if (memcmp(v, s_last, sizeof(v))) {
            const float dt = s_last_us ? (float)(now - s_last_us) / 1e6f : 0.05f;
            ls_brg_motion_step(&s_mo, s, usable && s_rate_us ? s_rate : NAN, dt);
            memcpy(s_last, v, sizeof(v));
            s_last_us = now;
        }
        const float n = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        if (n > 0.2f) {
            out->pitch = asinf(fmaxf(-1, fminf(1, s[1] / n))) * 57.29578f;
            out->roll = asinf(fmaxf(-1, fminf(1, s[0] / n))) * 57.29578f;
        }
    }
    out->motion = s_mo.state;
    out->flips = s_mo.flips;
    out->shakes = s_mo.shakes;
}

#if BRG_FEED
int ls_brg_command(int argc, char **argv)
{
    const int64_t now = esp_timer_get_time();
    if (argc >= 2 && !strcmp(argv[1], "off")) { s_sim.on = false; }
    else if (argc >= 3 && (!strcmp(argv[1], "head") || !strcmp(argv[1], "turn"))) {
        const bool turn = argv[1][0] == 't';
        const float v = strtof(argv[2], NULL), secs = argc > 3 ? strtof(argv[3], NULL) : 120.0f;
        if (!isfinite(v) || !(secs > 0) || secs > 3600) {
            LS_PUTS(t_ls_brg_usage, "usage: brg | brg head DEG [SECONDS] | brg turn DEG/S [SECONDS] [FROM] | brg off");
            return 1;
        }
        /* A turn starts from FROM, else from where a feed already is, else north. */
        const float at = s_sim.on ? s_sim.deg + s_sim.dps * (float)(now - s_sim.t0) / 1e6f : 0.0f;
        s_sim.deg = !turn ? v : argc > 4 ? strtof(argv[4], NULL) : at;
        s_sim.dps = turn ? v : 0;
        s_sim.t0 = now;
        s_sim.until = now + (int64_t)(secs * 1e6f);
        s_sim.on = true;
    }
    ls_brg_live_t l;
    ls_brg_live(&l);
    LS_PRINTF(t_ls_brg_status, "brg: heading %.0f %s %s sigma %.0f  %s  flips %u shakes %u  pitch %.0f roll %.0f\n",
              (double)l.head.deg, l.head.state == LS_BRG_HEAD_OK ? "OK" : l.head.state == LS_BRG_HEAD_SIM ? "SIM" :
              l.head.state == LS_BRG_HEAD_ROUGH ? "ROUGH" : "UNUSABLE", l.head.why, (double)l.head.sigma,
              ls_brg_motion_name(l.motion), (unsigned)l.flips, (unsigned)l.shakes, (double)l.pitch, (double)l.roll);
    return 0;
}
#endif
