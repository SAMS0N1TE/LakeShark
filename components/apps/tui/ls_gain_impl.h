/* Shared by the touch tray and rx.gain. The index is into the attached
   driver's table. AUTO has its own position outside the table. */
#include "ls_radio_select.h"
#include "lakeshark_backend.h"
#include "apps/fm/fm_state.h"
#include "p25_state.h"
#include "radio/rx_gain.h"
#include "radio/radio_endpoint.h"
#include "audio/audio_out.h"
#include <stdlib.h>

#pragma weak rx_lr_choice
#pragma weak rx_lr_choose
#ifdef ESP_PLATFORM
#include "apps/adsb/adsb_app.h"
#include "apps/rec/rec_state.h"
#pragma weak adsb_lr_applied_gain
#pragma weak rx_lr_meter
#pragma weak rx_hack_meter
#pragma weak rx_rtl_meter
#else
int ls_gain_fixture(ls_gain_t *g) __attribute__((weak));
#endif

extern void adsb_request_gain(int) __attribute__((weak));
extern void rec_preview_gain(int) __attribute__((weak));
extern int ls_lap_gain_target(int *) __attribute__((weak));
extern void ls_lap_gain_edit(int, int) __attribute__((weak));

extern int ls_wf_source_c6_gain(int) __attribute__((weak));
extern int ls_cell_gain_steps(int *, int *) __attribute__((weak));
extern void ls_cell_gain_set(int) __attribute__((weak));
extern int *ls_find_gain(int radio) __attribute__((weak));
extern int *ls_drone_gain(void) __attribute__((weak));
extern int *rec_catch_gain(void) __attribute__((weak));

static int *capture_setting(int job, int radio)
{
    if (job==LS_GAIN_DRONE && ls_drone_gain) return ls_drone_gain();
    if (job==LS_GAIN_CATCH && rec_catch_gain) return rec_catch_gain();
    if (job>=LS_GAIN_FIND && job<=LS_GAIN_SURVEY && ls_find_gain) return ls_find_gain(radio);
    return NULL;
}

static int capture_radio(int job)
{
    static const char *const owners[] = {"compass-find","fox-hunt","rfsurvey","drone-watch","CATCH"};
    if (job==LS_GAIN_SURVEY_LR) return LS_RSEL_LORA;
    if (job < LS_GAIN_FIND || job > LS_GAIN_CATCH) return LS_RSEL_NONE;
    return ls_rsel_sdr_held_by(owners[job-LS_GAIN_FIND]);
}

static int gain_owner(int job)
{
    if (job == LS_GAIN_SURVEY_LR) return RX_SURVEY;
    if (job == LS_GAIN_LAP) return RX_LAP;
    return job == LS_RSEL_P25 ? RX_P25 : job == LS_RSEL_WATERFALL ? RX_FALLS : RX_FM;
}

static int gain_nearest(const ls_gain_t *g, int value)
{
    int index = 0;
    for (int i = 1; i < g->count; i++)
        if (abs(g->steps[i] - value) < abs(g->steps[index] - value)) index = i;
    return index;
}

bool ls_gain_read(ls_gain_t *g, int job)
{
    g->live = false;
    int setting = 0;
    int radio;
    if (job == LS_GAIN_C6) {                    /* a table step, 0 being AUTO there */
        *g = (ls_gain_t){.job=job, .radio=-1, .count=80, .live=true};
        for (int i=0; i<80; i++) g->steps[i] = i+1;
        g->setting = ls_wf_source_c6_gain ? ls_wf_source_c6_gain(-1) : 0;
        g->automatic = !g->setting;
        g->applied = !g->automatic ? g->setting : ls_wf_source_c6_gain ? ls_wf_source_c6_gain(-2) : 0;
        g->index = g->applied > 0 ? g->applied-1 : 0;
        return true;
    }
    if (job == LS_GAIN_LAP) radio = ls_lap_gain_target ? ls_lap_gain_target(&setting) : -1;
    else if (job >= LS_GAIN_FIND) radio = capture_radio(job);
    else radio = (int)ls_rsel_effective(job);
    if (job == LS_RSEL_P25 && P25.lr_iq_active) radio = LS_RSEL_LORA;
    if ((job == LS_RSEL_FM || job == LS_RSEL_ACARS || job == LS_RSEL_PAGER) && FM.lr_iq_active) radio = LS_RSEL_LORA;
    if ((job == LS_RSEL_FM || job == LS_RSEL_PAGER) && FM.lr_sx) return false;   /* its AGC, and no level */
    if (job == LS_RSEL_SUBGHZ_READ && radio == LS_RSEL_LORA) return false;
    if (job == LS_RSEL_P25 && P25.lora_rx && !P25.lr_iq_active) return false;
    if (radio == LS_RSEL_P25_SPLIT) radio = LS_RSEL_SDR_RTL;
    if (radio == LS_RSEL_ADSB_DUAL) radio = LS_RSEL_LORA;
    if (g->job != job || radio != g->radio)
        *g = (ls_gain_t){.job=job, .radio=radio};
    if (radio != LS_RSEL_SDR_RTL && radio != LS_RSEL_SDR_HACKRF && radio != LS_RSEL_LORA)
        return false;
    if (job == LS_RSEL_CELL) {
        if (!ls_cell_gain_steps) return false;
        g->count = ls_cell_gain_steps(g->steps,&g->setting);
        g->applied = g->setting;
        g->live = false;
        for (int i=0;i<g->count;i++) if (g->steps[i]==g->setting) g->index=i;
        return g->count > 1;
    }
    const bool lr = radio == LS_RSEL_LORA;
    int *capture = capture_setting(job,radio);
    if (job >= LS_GAIN_FIND && job <= LS_GAIN_CATCH && !capture) return false;
    if (capture) g->setting = __atomic_load_n(capture,__ATOMIC_ACQUIRE);
    else if (job == LS_RSEL_ADSB) g->setting = lakeshark_adsb_gain_tenths();
    else if (lr) g->setting = rx_lr_choice ? rx_lr_choice(gain_owner(job)) : 0;
    else if (job == LS_GAIN_LAP) g->setting = setting;
    else if (job == LS_RSEL_P25) g->setting = P25.rtl_gain_tenths;
#ifdef ESP_PLATFORM
    else if (job == LS_RSEL_SUBGHZ_READ) {
        ls_iq_control_status_t status;
        rec_get_receiver_status(&status);
        g->setting = status.requested_gain_tenths_db;
    }
#endif
    else g->setting = FM.gain_tenths;
    g->automatic = !g->setting;
    g->applied = 0;
    g->read_step = -1;
    g->clips = 0;
    if (lr) {
        g->count = 13;
        for (int i=0; i<13; i++) g->steps[i] = job == LS_RSEL_ADSB ? (i+1)*496/13 : i+1;
        if (job == LS_RSEL_ADSB) {
            g->applied = g->setting ? (g->setting*13+495)/496 : 13;
#ifdef ESP_PLATFORM
            if (adsb_lr_applied_gain) g->read_step = adsb_lr_applied_gain();
            if (g->read_step > 0) g->applied = g->read_step;
#endif
        }
    }
#ifdef ESP_PLATFORM
    const bool hack = radio == LS_RSEL_SDR_HACKRF;
    const uint32_t now = (uint32_t)esp_timer_get_time();
    if (!lr && (!g->count || now-g->refresh >= 1000000)) {
        g->count = ls_radio_endpoint_fe_gains(hack ? LS_RADIO_ENDPOINT_HACKRF_USB :
                                             LS_RADIO_ENDPOINT_RTL_USB, g->steps, 64);
        g->refresh = now;
    }
    rx_meter_t *m = lr ? (rx_lr_meter ? rx_lr_meter() : NULL) :
                    hack ? (rx_hack_meter ? rx_hack_meter() : NULL) :
                           (rx_rtl_meter ? rx_rtl_meter() : NULL);
    if (!(lr && job == LS_RSEL_ADSB) && rx_meter_live(m,now)) {
        g->live = true;
        g->automatic = capture && job<=LS_GAIN_SURVEY ? !g->setting : m->automatic;
        g->applied = m->applied;
        g->read_step = m->read_step;
        g->peak = m->peak;
        g->noise = m->noise;
        g->levelpm = m->levelpm;
        g->noisepm = m->noisepm;
        g->clips = m->clips;
        g->lna = m->lna;
        g->vga = m->vga;
        g->amp = m->amp;
    }
#else
    if (ls_gain_fixture) ls_gain_fixture(g);
#endif
    g->index = gain_nearest(g, g->setting);
    return g->count > 1;
}

static int gain_pointer(const ls_gain_t *g)
{
    if (g->radio == LS_RSEL_LORA) {
        const bool known = g->job == LS_RSEL_ADSB ? g->read_step > 0 : g->live;
        if (known && g->applied >= 1 && g->applied <= g->count)
            return g->applied - 1;
        return -1;
    }
    if (!g->live) return -1;
    if (!g->automatic) return g->index;
    /* RTL uses -1 when the tuner cannot report its current automatic gain. */
    if (g->radio == LS_RSEL_SDR_RTL && g->read_step >= 0) return gain_nearest(g, g->applied);
    return -1;
}

/* Use the same live value in the legacy deck, scanner and tray.
   Keep the saved request intact for the editor and future tuners. */
int ls_gain_text(int job, char *out, size_t size)
{
    static ls_gain_t g; /* Cache the driver table between paint calls. */
    if (!ls_gain_read(&g,job) || !g.live) snprintf(out,size,"--");
    else if (g.automatic) snprintf(out,size,"AUTO");
    else if (g.radio == LS_RSEL_LORA) snprintf(out,size,"STEP %d",g.applied);
    else snprintf(out,size,"%d.%d",g.applied/10,g.applied%10);
    return g.live && !g.automatic ? g.applied : 0;
}

void ls_gain_set(ls_gain_t *g, int index, bool save)
{
    if (index >= g->count || index < -1) return;
    int v = index < 0 ? 0 : g->steps[index];
    /* The old settings API reserves 0 for AUTO. Both USB drivers map
       the first positive unit to their manual zero step. */
    if (!v && index >= 0) v = 1;
    int *capture = capture_setting(g->job,g->radio);
    if (g->job==LS_GAIN_C6) { if (ls_wf_source_c6_gain) ls_wf_source_c6_gain(v); }
    else if (g->job==LS_RSEL_CELL) {
        if (ls_cell_gain_set) ls_cell_gain_set(v);
    } else if (capture) __atomic_store_n(capture,v,__ATOMIC_RELEASE);
    else if (g->job == LS_RSEL_ADSB) {
        if (save || !adsb_request_gain) lakeshark_adsb_set_gain(v);
        else adsb_request_gain(v);
    } else if (g->radio == LS_RSEL_LORA) {
        if (rx_lr_choose) rx_lr_choose(gain_owner(g->job),v,save);
    }
    else if (g->job == LS_GAIN_LAP) {
        if (ls_lap_gain_edit) ls_lap_gain_edit(g->radio,v);
    } else if (g->job == LS_RSEL_P25) {
        if (save) lakeshark_p25_set_gain(v);
        else p25_request_gain(v);
#ifdef ESP_PLATFORM
    } else if (g->job == LS_RSEL_SUBGHZ_READ) {
        if (save || !rec_preview_gain) rec_set_gain(v);
        else rec_preview_gain(v);
#endif
    } else if (save) lakeshark_fm_set_gain(v);
    else lakeshark_fm_set_gain_live(v);
    g->index = index < 0 ? 0 : index;
    g->setting = v;
}

const char *ls_gain_command(const char *command)
{
    static char result[160];
    ls_gain_t g = {0};
    int job;
    const char *op = strchr(command,'.');
    if (!op) return NULL;
    if (!strncmp(command,"fm.",3)) job = LS_RSEL_FM;
    else if (!strncmp(command,"p25.",4)) job = LS_RSEL_P25;
    else if (!strncmp(command,"adsb.",5)) job = LS_RSEL_ADSB;
    else return NULL;
    op++;
    if (!ls_gain_read(&g,job)) return NULL;
    if (strcmp(op,"read")) {
        const bool save = *op != '~';
        if (!save) op++;
        int i;
        if (!strcmp(op,"auto")) i = -1;
        else if (!strcmp(op,"up")) i = g.setting ? g.index+1 : 0;
        else if (!strcmp(op,"down")) i = g.setting ? g.index-1 : g.count-1;
        else {
            if (*op < '0' || *op > '9') return NULL;
            char *tail;
            long n = strtol(op,&tail,10);
            if (*tail || n >= g.count) return NULL;
            i = (int)n;
        }
        if (i >= g.count) return NULL;
        ls_gain_set(&g,i,save);
        ls_gain_read(&g,job);
    }
    snprintf(result,sizeof(result),"%s count=%d index=%d auto=%d applied=%d live=%d level=%d noise=%d clips=%d reg=%d levelpm=%d noisepm=%d",
             g.radio == LS_RSEL_LORA ? "LR" : g.radio == LS_RSEL_SDR_HACKRF ? "HackRF" : "RTL",
             g.count,g.setting ? g.index : -1,g.automatic,g.applied,g.live,g.peak,g.noise,g.clips,g.read_step,g.levelpm,g.noisepm);
    return result;
}
