/* US FAN FSK PHY header and frame counts; nearby utility dependent.

   The LR2021 has a Wi-SUN modem. The SX1262 takes the same three modes with
   its FSK packet engine: it triggers on 24 bits of the preamble and keeps the
   255 bytes behind them, and lorafam_sun_next finds the start of frame, the
   header and the check sum in those. Both starts are heard at once, without
   and with FEC; behind the second the header is coded and only counted. */
#include "exp_lorafam.h"
#include "ls_lora.h"
#include <stdlib.h>
#include "ls_textpack.h"
extern const ls_experiment_t exp_wisun;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static EXT_RAM_BSS_ATTR lf_view_t s_view;
static EXT_RAM_BSS_ATTR lf_more_t s_more;
static EXT_RAM_BSS_ATTR uint8_t s_frame[255];
static EXT_RAM_BSS_ATTR uint8_t s_raw[255];
static size_t s_raw_bit = sizeof(s_raw) * 8;
static float s_raw_dbm;
static bool s_on_sx;
static uint32_t s_coded;
static unsigned s_mode, s_channel, s_fec = 1;
static const char *const MODES[] = {"1b 50 kbps", "2a 100 kbps", "3 150 kbps"};
static const char *const FECS[] = {"none", "NRNSC interleave", "RSC", "RSC interleave"};
static uint32_t channel_hz(unsigned mode, unsigned channel) { return mode==2 ? 902600000u+channel*600000u : 902200000u+channel*200000u; }
static bool on_sx(void) { return ls_lora_fitted() == LS_LORA_CHIP_SX126X; }
static esp_err_t sx_start(unsigned mode, unsigned channel)
{
    /* Index 0.5; the filter leaves 20 kHz and more for two crystals. */
    static const struct { uint32_t bps, dev, bw; } M[] = {{50000, 12500, 117300}, {100000, 25000, 187200}, {150000, 37500, 312000}};
    const ls_fsk_cfg_t c = { .freq_hz = channel_hz(mode, channel), .bitrate = M[mode].bps, .deviation_hz = M[mode].dev, .bandwidth_hz = M[mode].bw,
                             .sync_word = 0x55555500u, .sync_bits = 24, .payload_bytes = sizeof(s_raw), .rssi_at_sync = true };
    s_raw_bit = sizeof(s_raw) * 8;
    return ls_lora_fsk_begin(&c);
}
/* As lr20xx_exp_poll: the frame's length, -1 a bad one, -2 longer than fits. */
static int sx_poll(uint8_t *out, size_t cap, lr20xx_engine_packet_t *p)
{
    lorafam_sun_t f;
    if (s_raw_bit >= sizeof(s_raw) * 8) {
        if (ls_lora_fsk_poll(s_raw, sizeof(s_raw), &s_raw_dbm) != (int)sizeof(s_raw)) return 0;
        s_raw_bit = 0;
    }
    if (!lorafam_sun_next(s_raw, sizeof(s_raw), &s_raw_bit, out, cap, &f)) return 0;
    if (f.n == -3) { portENTER_CRITICAL(&s_lock); s_coded++; portEXIT_CRITICAL(&s_lock); return 0; }
    *p = (lr20xx_engine_packet_t){ .phr = f.phr, .length = f.length, .rssi_dbm = s_raw_dbm, .snr_db = 0 };
    return f.n;
}
static bool start(char *why, size_t n)
{
    unsigned mode, channel, fec;
    portENTER_CRITICAL(&s_lock); mode=s_mode; channel=s_channel; fec=s_fec; portEXIT_CRITICAL(&s_lock);
    s_on_sx = on_sx();
    if (s_on_sx) fec = 0;
    const esp_err_t err = s_on_sx ? sx_start(mode, channel) : lr20xx_exp_begin(LR20XX_ENGINE_WISUN, mode, channel, fec);
    if (err != ESP_OK) { lf_start_fail(why, n, s_on_sx ? "SX1262 Wi-SUN" : "LR2021 Wi-SUN", err); return false; }
    portENTER_CRITICAL(&s_lock); s_coded = 0; memset(&s_view, 0, sizeof(s_view)); memset(&s_more, 0, sizeof(s_more)); s_more.t0=esp_timer_get_time(); s_view.preset=mode; s_view.channel=channel; s_view.fec=fec; portEXIT_CRITICAL(&s_lock); return true;
}
static void stop(void) { if (s_on_sx) (void)ls_lora_fsk_end(); else (void)lr20xx_exp_end(); }
static void poll(void)
{
    lr20xx_engine_packet_t p;
    const int n = s_on_sx ? sx_poll(s_frame, sizeof(s_frame), &p) : lr20xx_exp_poll(s_frame, sizeof(s_frame), &p);
    if (!n) return;
    lorafam_phr_t phr = {0}; uint8_t type=0;
    const bool phr_ok = (n > 0 || n == -2) && lorafam_wisun_phr(p.phr, &phr);
    const bool mac_ok = n > 0 && phr_ok && !phr.mode_switch && lorafam_wisun_mac(s_frame, n, &type);
    portENTER_CRITICAL(&s_lock);
    if (n < 0 && n != -2) s_view.errors++;
    else {
        s_view.phr_count++; s_view.packet=p; s_view.phr=phr; s_view.phr_ok=phr_ok; s_view.mac_type=type; s_view.mac_ok=mac_ok;
        if (!phr_ok) s_view.bad++;
        if (n == -2) s_view.large++; else s_view.frames++;
        lf_heard(&s_more, &s_view, -1, s_view.preset, mac_ok ? type : 15, lorafam_wisun_ms(s_view.preset, s_view.fec != 0, p.length), NULL, mac_ok);
    }
    portEXIT_CRITICAL(&s_lock);
}
void exp_wisun_net(exp_net_t *o)
{
    memset(o, 0, sizeof(*o));
    portENTER_CRITICAL(&s_lock);
    lf_net(o, &s_view, &s_more);
    const unsigned mode = s_more.t0 ? s_view.preset : s_mode, channel = s_more.t0 ? s_view.channel : s_channel;
    portEXIT_CRITICAL(&s_lock);
    o->frames = s_view.phr_count;
    o->hz = channel_hz(mode, channel);
    o->bw_hz = mode==2 ? 600000 : 200000;
    snprintf(o->plan, sizeof(o->plan), "%s", MODES[mode]);
    o->slots = 3;
    for (int i = 0; i < 3; i++) snprintf(o->slot[i], sizeof(o->slot[i]), "%.2s", MODES[i]);
}
static int lines(char (*out)[LS_EXP_LINE], int max)
{
    lf_view_t v; unsigned mode, channel, fec; uint32_t coded;
    portENTER_CRITICAL(&s_lock); v=s_view; coded=s_coded; mode=s_mode; channel=s_channel; fec=s_fec; portEXIT_CRITICAL(&s_lock);
    if (v.phr_count) { mode=v.preset; channel=v.channel; fec=v.fec; }
    const uint32_t hz = channel_hz(mode, channel);
    int n=0;
#define LINE(...) do { if (n < max) snprintf(out[n++], LS_EXP_LINE, __VA_ARGS__); } while (0)
    LINE("US mode %s channel %u %.3f MHz", MODES[mode], channel, hz/1e6);
    if (on_sx()) LINE("2-FSK without FEC; %lu frames with it, not read", (unsigned long)coded);
    else LINE("2-FSK FEC %s whitening ON", FECS[fec]);
    LINE("PHR %lu frames %lu errors %lu", (unsigned long)v.phr_count, (unsigned long)v.frames, (unsigned long)v.errors);
    LINE("Bad PHR %lu oversized dropped %lu", (unsigned long)v.bad, (unsigned long)v.large);
    if (v.phr_count) {
        LINE("PHR %04X len %u RSSI %.1f dBm", v.packet.phr, v.packet.length, (double)v.packet.rssi_dbm);
        if (v.phr_ok) LINE("PHR length %u FCS %u DW %u switch %u", v.phr.length, v.phr.crc16 ? 16 : 32, v.phr.whitening, v.phr.mode_switch);
        if (v.mac_ok) LINE("IEEE 802.15.4 MAC frame type %u", v.mac_type);
        else LINE("MAC unavailable / unsupported header");
    } else LINE("Waiting for utility FAN traffic");
    LINE("Nearby meters may use a different PHY");
#undef LINE
    return n;
}
static bool configure(int argc, char **argv, char *why, size_t n)
{
    unsigned mode;
    if (argc!=2 || (strcmp(argv[0],"1b") && strcmp(argv[0],"2a") && strcmp(argv[0],"3"))) goto bad;
    mode=!strcmp(argv[0],"1b") ? 0 : !strcmp(argv[0],"2a") ? 1 : 2;
    char *end; long ch=strtol(argv[1], &end, 10);
    if (!*argv[1] || *end || ch<0 || ch>(mode==2 ? 41 : 128)) goto bad;
    portENTER_CRITICAL(&s_lock); s_mode=mode; s_channel=(unsigned)ch; portEXIT_CRITICAL(&s_lock); return true;
bad:
    LS_SNPUTS(t_exp_wisun_mode_1b_2a_channel, why, n, "mode 1b/2a channel 0..128; mode 3 0..41"); return false;
}
static int get(const ls_opt_t *o) { portENTER_CRITICAL(&s_lock); int v=o->arg ? s_fec : s_mode; portEXIT_CRITICAL(&s_lock); return v; }
static void restart(void) { if (ls_exp_running()==&exp_wisun) ls_exp_start(&exp_wisun); }
static void set(const ls_opt_t *o,int v)
{
    portENTER_CRITICAL(&s_lock);
    if (o->arg) { if (v>=0 && v<4) s_fec=v; }
    else if (v>=0 && v<3) { s_mode=v; if (v==2 && s_channel>41) s_channel=41; }
    portEXIT_CRITICAL(&s_lock); restart();
}
static double channel(const ls_opt_t *o) { (void)o; portENTER_CRITICAL(&s_lock); unsigned v=s_channel; portEXIT_CRITICAL(&s_lock); return v; }
static void set_channel(const ls_opt_t *o,double v) { (void)o; portENTER_CRITICAL(&s_lock); s_channel=(unsigned)v; if (s_mode==2 && s_channel>41) s_channel=41; portEXIT_CRITICAL(&s_lock); restart(); }
int exp_wisun_channel(int step)
{
    const int most = s_mode==2 ? 41 : 128;
    if (step) set_channel(NULL, ((int)s_channel + step + most + 1) % (most + 1));
    return (int)s_channel;
}
static const char *fec_why(const ls_opt_t *o) { (void)o; return on_sx() ? "SX1262: frames without FEC" : NULL; }
static const ls_opt_t OPTS[] = {
    {.label="MODE",.kind=LS_OPT_CYCLE,.names=MODES,.n=3,.get=get,.set=set},
    {.label="CHANNEL",.kind=LS_OPT_NUMBER,.num=channel,.set_num=set_channel,.lo=0,.hi=128,.unit="Plan 1: 0..128; plan 3: 0..41"},
    {.label="FEC",.kind=LS_OPT_CYCLE,.names=FECS,.n=4,.get=get,.set=set,.arg=1,.why_not=fec_why},
};
const ls_experiment_t exp_wisun = {
    .id="wisun",.name="WI-SUN METERS",.sub="US FAN 2-FSK modes 1b/2a/3, PHR recon",.maturity=LS_EXP_TRYING, .lr2021_only=true, .sx_fsk=true,
    .needs="a Wi-SUN smart meter network nearby",.start=start,.stop=stop,.poll=poll,.lines=lines,
    .configure=configure,.opts=OPTS,.n_opts=3,
};
