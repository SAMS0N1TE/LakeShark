/* US classic Z-Wave, promiscuous HomeIDs, FCS checked here. The LR2021 scans
   its three rates; the SX1262 hears R1 and R2 at once in one 125 kHz of I/Q. */
#include "exp_lorafam.h"
#include "fsk_bits.h"
#include "lr_wf_session.h"
#include <math.h>
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static EXT_RAM_BSS_ATTR lf_view_t s_view;
static EXT_RAM_BSS_ATTR lf_more_t s_more;
static EXT_RAM_BSS_ATTR uint8_t s_frame[255];
#define SX_HZ 908410000u                 /* between R1's 908.42 and R2's 908.40 */
typedef struct { fsk_bits_t bits; uint8_t rate, n, half, frame[64]; bool have_half; } sx_rx_t;
static EXT_RAM_BSS_ATTR sx_rx_t s_sx[2];
static EXT_RAM_BSS_ATTR struct { uint8_t rate, n, frame[64]; } s_heard[8];
static unsigned s_put, s_took, s_lost;
static bool s_on_sx;
static void sx_frame(sx_rx_t *r)
{
    portENTER_CRITICAL(&s_lock);
    if (s_put - s_took < 8) {
        s_heard[s_put & 7].rate = r->rate; s_heard[s_put & 7].n = r->n;
        memcpy(s_heard[s_put & 7].frame, r->frame, r->n); s_put++;
    } else s_lost++;
    portEXIT_CRITICAL(&s_lock);
}
/* Bytes behind the start of frame. R1 is Manchester: two of these make one. */
static void sx_byte(void *ctx, uint8_t b, bool restarted, bool inverted)
{
    sx_rx_t *r = ctx;
    if (restarted) { r->n = 0; r->have_half = false; }
    if (inverted) b = (uint8_t)~b;
    if (r->n == 255) return;                                  /* waits for the next frame */
    if (r->rate == 1) {
        uint8_t v = 0;
        for (int k = 6; k >= 0; k -= 2) {
            const unsigned two = b >> k & 3;
            if (two == 0 || two == 3) { r->n = 255; return; }
            v = (uint8_t)(v << 1 | (two == 2));
        }
        if (!r->have_half) { r->half = v; r->have_half = true; return; }
        r->have_half = false; b = (uint8_t)(r->half << 4 | v);
    }
    r->frame[r->n++] = b;
    if (r->n < 8) return;
    const unsigned len = r->frame[7];
    if (len < 10 || len > sizeof(r->frame)) { r->n = 255; return; }
    if (r->n == len) { sx_frame(r); r->n = 255; }
}
static void sx_heard(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)ctx; (void)spare;
    for (int k = 0; k < 2; k++) {
        if (!data) { fsk_bits_reset(&s_sx[k].bits); s_sx[k].n = 255; }
        else fsk_bits_feed(&s_sx[k].bits, (const int16_t *)(const void *)data, (int)(bytes / 4));
    }
}
static esp_err_t sx_start(void)
{
    s_put = s_took = s_lost = 0;
    for (int k = 0; k < 2; k++) { s_sx[k].rate = (uint8_t)(k + 1); s_sx[k].n = 255; }
    if (!fsk_bits_init(&s_sx[0].bits, 125000, 19200, 20000, 0x6666aa55u, sx_byte, &s_sx[0]) ||
        !fsk_bits_init(&s_sx[1].bits, 125000, 40000, 20000, 0x555555f0u, sx_byte, &s_sx[1])) return ESP_ERR_INVALID_ARG;
    return lr_wf_start_consumer(SX_HZ, sx_heard, NULL);
}
static int sx_poll(uint8_t *out, lr20xx_engine_packet_t *p)
{
    int n = 0;
    portENTER_CRITICAL(&s_lock);
    s_view.errors = s_lost;
    if (s_took != s_put) {
        n = s_heard[s_took & 7].n;
        memcpy(out, s_heard[s_took & 7].frame, (size_t)n);
        *p = (lr20xx_engine_packet_t){ .rate = s_heard[s_took & 7].rate, .length = n, .rssi_dbm = NAN, .snr_db = NAN };
        s_took++;
    }
    portEXIT_CRITICAL(&s_lock);
    return n;
}
static bool start(char *why, size_t n)
{
    s_on_sx = lr_wf_sx();
    if (s_on_sx) {
        portENTER_CRITICAL(&s_lock); memset(&s_view, 0, sizeof(s_view)); memset(&s_more, 0, sizeof(s_more)); s_more.t0 = esp_timer_get_time(); portEXIT_CRITICAL(&s_lock);
        const esp_err_t e = sx_start();
        if (e != ESP_OK) snprintf(why, n, "SX1262 I/Q: %s", esp_err_to_name(e));
        return e == ESP_OK;
    }
    const esp_err_t err = lr20xx_exp_begin(LR20XX_ENGINE_ZWAVE, 0, 0, 0);
    if (err != ESP_OK) { lf_start_fail(why, n, "LR2021 Z-Wave", err); return false; }
    portENTER_CRITICAL(&s_lock); memset(&s_view, 0, sizeof(s_view)); memset(&s_more, 0, sizeof(s_more)); s_more.t0 = esp_timer_get_time(); portEXIT_CRITICAL(&s_lock); return true;
}
static void stop(void) { if (s_on_sx) lr_wf_stop_if(sx_heard, NULL); else (void)lr20xx_exp_end(); }
static void poll(void)
{
    lr20xx_engine_packet_t p;
    const int n = s_on_sx ? sx_poll(s_frame, &p) : lr20xx_exp_poll(s_frame, sizeof(s_frame), &p);
    if (!n) return;
    lorafam_zwave_t z = {0};
    const bool parsed = n > 0 && lorafam_zwave(s_frame, n, p.rate, &z);
    portENTER_CRITICAL(&s_lock);
    if (n < 0) s_view.errors++;
    else {
        s_view.frames++; s_view.packet = p; s_view.zwave = z; s_view.mac_ok = parsed;
        const bool ok = parsed && z.checksum_ok;
        int at = -1;
        if (!ok) s_view.bad++;
        else at = (int)lf_node_add(&s_view, z.homeid, z.source, 0, z.type, p.rssi_dbm);
        lf_heard(&s_more, &s_view, at, p.rate ? p.rate - 1u : 0, z.type, lorafam_zwave_ms(p.rate, p.length), NULL, ok);
    }
    portEXIT_CRITICAL(&s_lock);
}
void exp_zwave_net(exp_net_t *o)
{
    static const char *const R[] = { "908.42", "908.40", "916.00" };
    memset(o, 0, sizeof(*o));
    portENTER_CRITICAL(&s_lock);
    lf_net(o, &s_view, &s_more);
    portEXIT_CRITICAL(&s_lock);
    o->hz = 908400000u;
    const bool sx = lr_wf_sx();
    snprintf(o->plan, sizeof(o->plan), sx ? "US, R1 AND R2" : "US, THREE SPEEDS");
    o->slots = sx ? 2 : 3;
    for (int i = 0; i < o->slots; i++) snprintf(o->slot[i], sizeof(o->slot[i]), "%s", R[i]);
}
static int lines(char (*out)[LS_EXP_LINE], int max)
{
    lf_view_t v; portENTER_CRITICAL(&s_lock); v = s_view; portEXIT_CRITICAL(&s_lock);
    int n = 0;
#define LINE(...) do { if (n < max) snprintf(out[n++], LS_EXP_LINE, __VA_ARGS__); } while (0)
    if (lr_wf_sx()) { LINE("US R1 908.420 and R2 908.400 together"); LINE("9.6 / 40 kbps from I/Q; HomeID filter OFF"); }
    else { LINE("US scan R1 908.420 R2 908.400 R3 916.000"); LINE("9.6 / 40 / 100 kbps; HomeID filter OFF"); }
    LINE("RX %lu bad FCS/header %lu bus %lu", (unsigned long)v.frames, (unsigned long)v.bad, (unsigned long)v.errors);
    if (v.frames) {
        if (isnan(v.packet.rssi_dbm)) LINE("RATE R%u len %u", v.packet.rate, v.packet.length);
        else LINE("RATE R%u len %u RSSI %.1f dBm", v.packet.rate, v.packet.length, (double)v.packet.rssi_dbm);
        if (v.mac_ok) {
            LINE("HOME %08lX SRC %u DST %s%u", (unsigned long)v.zwave.homeid, v.zwave.source, v.zwave.dest_known ? "" : "?", v.zwave.dest);
            LINE("FC %04X type %u length %u FCS %s", v.zwave.control, v.zwave.type, v.zwave.length, v.zwave.checksum_ok ? "OK" : "BAD");
        } else LINE("Unparsed MAC (beam/short/unknown)");
    } else LINE("Waiting for a nearby Z-Wave network");
    LINE("HOME / NODE / COUNT / TYPES / RSSI");
    for (unsigned i=0; i<LF_NODES && n<max; i++) if (v.nodes[i].count) {
        if (isnan(v.nodes[i].rssi)) LINE("%08lX %3lu %5lu %04X -", (unsigned long)v.nodes[i].network, (unsigned long)v.nodes[i].id,
                                         (unsigned long)v.nodes[i].count, v.nodes[i].types);
        else LINE("%08lX %3lu %5lu %04X %.1f", (unsigned long)v.nodes[i].network, (unsigned long)v.nodes[i].id,
             (unsigned long)v.nodes[i].count, v.nodes[i].types, (double)v.nodes[i].rssi);
    }
#undef LINE
    return n;
}
const ls_experiment_t exp_zwave = {
    .id="zwave", .name="Z-WAVE SNIFFER", .sub="US R1/R2/R3 channel scan, header statistics", .maturity=LS_EXP_TRYING, .lr2021_only=true, .sx_iq=true,
    .needs="an active US Z-Wave network nearby", .start=start, .stop=stop, .poll=poll, .lines=lines,
};
