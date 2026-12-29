/* See lap_listen.h. */
#include "lap_listen.h"
#include "lap_rate.h"
#include "lap_rxwhy.h"
#include <stdio.h>
#include <string.h>

static lap_listen_t *picking;           /* the list's callback carries no pointer */

void lap_listen_init(lap_listen_t *r, uint64_t hz, uint32_t rate)
{
    memset(r, 0, sizeof(*r));
    r->hz = hz; r->rate = rate; r->gain = LAP_GAIN_AUTO; r->radio = -1; r->on = true;
}
static void shut(lap_listen_t *r)
{
    if (r->h > 0) { lap_rx_close(r->h); r->let_go_ms = lap_millis() | 1u; }
    r->h = 0; r->radio = -1; r->run_ms = 0;
}
static bool reaches(const lap_listen_t *r, const lap_radio_info_t *i)
{
    if (r->flags & LAP_LISTEN_HANDHELD) {
        if (i->kind == LAP_RADIO_KIND_SX1262)
            return i->present && (i->features & LAP_RXF_NFM16) && r->hz >= i->min_hz &&
                   r->hz <= i->max_hz && r->hz <= 959990000u;
        if (i->kind != LAP_RADIO_KIND_LR2021) return false;
    }
    return i->present && (i->features & LAP_RXF_IQ) && r->hz >= i->min_hz && r->hz <= i->max_hz &&
           !(r->flags & LAP_LISTEN_NO_LR && i->kind == LAP_RADIO_KIND_LR2021);
}
static int choose(lap_listen_t *r)
{
    int best = -1, score = 0, held = -1, near = -1;
    for (int i = 0; i < r->n; i++) {
        const lap_radio_info_t *q = &r->radios[i];
        if (r->want[0] && strcmp(q->name, r->want)) continue;
        if (q->present) near = i;
        if (!reaches(r, q)) continue;
        if (q->busy) { held = i; continue; }
        const bool lr = q->kind == LAP_RADIO_KIND_LR2021;
        const int s = 1 + (lr == !(r->flags & LAP_LISTEN_SDR_FIRST)) + (q->max_rate >= r->rate);
        if (s > score) { score = s; best = i; }
    }
    if (best >= 0) return best;
    if (held >= 0) lap_rx_why(r->why, sizeof(r->why), LAP_RX_EBUSY, held);
    else if (r->flags & LAP_LISTEN_HANDHELD) snprintf(r->why, sizeof(r->why), "Need LR or SX with NFM firmware");
    else if (near >= 0) snprintf(r->why, sizeof(r->why), "%s does not hear %u MHz", r->radios[near].name, (unsigned)(r->hz / 1000000u));
    else if (r->want[0]) snprintf(r->why, sizeof(r->why), "%s is not there. RADIO picks another", r->want);
    else snprintf(r->why, sizeof(r->why), "No radio: fit the LR2021 or plug in an SDR");
    return -1;
}
bool lap_listen_step(lap_listen_t *r)
{
    if (!r->on) return false;
    if (r->h > 0) {
        if (!lap_rx_status(r->h, &r->st) && r->st.state >= 0) {
            if (r->st.state != LAP_RX_RUNNING) return false;
            if (!r->run_ms) r->run_ms = lap_millis() ? lap_millis() : 1;
            return true;
        }
        lap_rx_why(r->why, sizeof(r->why), r->st.state < 0 ? r->st.state : LAP_RX_EIO, r->radio);
        shut(r);
        r->tried = true; r->tried_ms = lap_millis();
    }
    if (r->tried && lap_millis() - r->tried_ms < 2000) return false;
    r->tried = true; r->tried_ms = lap_millis();
    r->n = lap_radio_list(r->radios, LAP_RADIOS_MAX);
    if (r->n < 0) r->n = 0;
    const int i = choose(r);
    if (i < 0) return false;
    if ((r->flags & LAP_LISTEN_HANDHELD) && r->radios[i].kind==LAP_RADIO_KIND_SX1262)
        r->cfg = (lap_rx_config_t){r->hz, LAP_NFM_RATE, LAP_GAIN_AUTO, LAP_RX_NFM16};
    else r->cfg = (lap_rx_config_t){ r->hz, lap_rate(i, r->rate, 0), r->gain, r->flags & LAP_LISTEN_NO_IQ ? LAP_RX_SPECTRUM_ONLY : 0 };
    r->h = lap_rx_open(i, &r->cfg);
    if (r->h == LAP_RX_EBUSY && r->let_go_ms && lap_millis() - (r->let_go_ms & ~1u) < 4000) {      /* nobody else: our own last session */
        r->h = 0; r->tried = false; r->why[0] = 0;
        return false;
    }
    if (r->h <= 0) {
        lap_rx_why(r->why, sizeof(r->why), r->h, i);
        r->h = 0;
        return false;
    }
    r->radio = i; r->why[0] = 0;
    return false;
}
int lap_listen_read(lap_listen_t *r, int16_t *iq, int max_pairs)
{
    const int n = r->h > 0 && r->run_ms ? lap_rx_read(r->h, iq, max_pairs, &r->meta) : 0;
    return n > 0 ? n : 0;
}
bool lap_listen_tune(lap_listen_t *r, uint64_t hz)
{
    r->hz = hz;
    if (r->h > 0 && r->radio >= 0 && reaches(r, &r->radios[r->radio])) return !lap_rx_tune(r->h, hz);
    shut(r); r->tried = false;
    return true;
}
void lap_listen_on(lap_listen_t *r) { r->on = true; r->tried = false; }
void lap_listen_off(lap_listen_t *r) { r->on = false; shut(r); }
static void picked(int i)
{
    lap_listen_t *r = picking;
    if (!r) return;
    snprintf(r->want, sizeof(r->want), "%s", i > 0 && i <= r->n ? r->radios[i - 1].name : "");
    shut(r);
    r->on = true; r->tried = false;
}
void lap_listen_pick(lap_listen_t *r, const char *title)
{
    static char line[48];               /* the list copies it from app memory */
    picking = r;
    r->n = lap_radio_list(r->radios, LAP_RADIOS_MAX);
    if (r->n < 0) r->n = 0;
    if (!lap_picker_open(title, picked)) return;
    lap_picker_add("ANY", "the first that hears it");
    int at = 0;
    for (int i = 0; i < r->n; i++) {
        const lap_radio_info_t *q = &r->radios[i];
        if (q->why[0] || !q->present) snprintf(line, sizeof(line), "%s", q->why[0] ? q->why : "not there");
        else if (!(q->features & LAP_RXF_IQ)) snprintf(line, sizeof(line), "no raw signal for apps");
        else snprintf(line, sizeof(line), "%u-%u MHz", (unsigned)(q->min_hz / 1000000u), (unsigned)(q->max_hz / 1000000u));
        lap_picker_add(q->name, line);
        if (!strcmp(q->name, r->want)) at = i + 1;
    }
    lap_picker_select(at);
}
const char *lap_listen_word(const lap_listen_t *r)
{
    return !r->on ? "OFF" : r->run_ms ? "LIVE" : r->h > 0 ? "OPENING" : strstr(r->why, "in use") || strstr(r->why, "frees") ? "BUSY" : r->tried ? "NO RADIO" : "OPENING";
}
uint8_t lap_listen_ink(const lap_listen_t *r)
{
    return LAP_ATTR(!r->on ? LAP_WHITE : r->run_ms ? LAP_UI_LIVE : r->why[0] ? LAP_UI_ALARM : LAP_UI_WARN, LAP_BLACK);
}
const char *lap_listen_name(const lap_listen_t *r)
{
    return r->radio >= 0 && r->radio < r->n ? r->radios[r->radio].name : r->want[0] ? r->want : "ANY";
}
