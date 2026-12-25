/* Host-only scanner controls; RF progression is tested separately. */
#include "scan_engine.h"
#include "scan_channels.h"
#include <stdio.h>
#include <string.h>
static scan_channel_t channels[SCAN_MAX_CHANNELS];
static int count, zone = -1, candidate = -1;
static int threshold=4,hang=3000;
static bool active, hold;
static bool mixed, location;
void scan_engine_set_mixed(bool on) { scan_engine_stop(); mixed = on; }
bool scan_engine_mixed(void) { return mixed; }
bool scan_engine_decoder_handoff(void) { return false; }
void scan_engine_set_location(bool on) { scan_engine_stop(); location = on; }
bool scan_engine_location(void) { return location; }
bool scan_engine_location_ready(void) { return false; }
void scan_engine_receiver_status(ls_iq_control_status_t *out) { memset(out, 0, sizeof(*out)); }
static scan_src_t source;
static uint32_t lo = 150000000, hi = 162000000, step = 12500;
int scan_channels_count(void)
{
    return count;
}
const scan_channel_t *scan_channel_get(int i)
{
    return i >= 0 && i < count ? &channels[i] : NULL;
}
int scan_channel_add(const char *name, uint32_t hz, scan_mode_t mode, uint8_t z)
{
    if (count == SCAN_MAX_CHANNELS)
        return -1;
    scan_channel_t *c = &channels[count];
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "%s", name);
    c->freq_hz = hz;
    c->mode = mode;
    c->zone = z;
    c->flags = SCAN_FLAG_ENABLED;
    return count++;
}
int scan_channel_find_freq_zone(uint32_t hz, uint8_t z)
{
    for (int i = 0; i < count; i++)
        if (channels[i].freq_hz == hz && channels[i].zone == z)
            return i;
    return -1;
}
bool scan_channel_set_enabled(int i, bool enabled)
{
    if (i < 0 || i >= count)
        return false;
    if (enabled)
        channels[i].flags |= SCAN_FLAG_ENABLED;
    else
        channels[i].flags &= ~SCAN_FLAG_ENABLED;
    return true;
}
static bool set_flag(int i, uint8_t flag, bool on)
{
    if (i < 0 || i >= count)
        return false;
    if (on)
        channels[i].flags |= flag;
    else
        channels[i].flags &= (uint8_t)~flag;
    return true;
}
bool scan_channel_set_lockout(int i, bool on)  { return set_flag(i, SCAN_FLAG_LOCKOUT, on); }
bool scan_channel_set_priority(int i, bool on) { return set_flag(i, SCAN_FLAG_PRIORITY, on); }
bool scan_channel_remove(int i)
{
    if (i < 0 || i >= count)
        return false;
    for (int n = i; n + 1 < count; n++)
        channels[n] = channels[n + 1];
    count--;
    return true;
}
bool scan_channel_set_tone(int i, uint16_t selection)
{
    if (i < 0 || i >= count || selection > 258 || channels[i].mode != SCAN_MODE_NFM)
        return false;
    channels[i].rsv = (uint8_t)selection;
    channels[i].flags = (channels[i].flags & ~SCAN_FLAG_TONE_HIGH) |
                        (selection & 256 ? SCAN_FLAG_TONE_HIGH : 0);
    return true;
}
void scan_engine_start(void)
{
    active = true;
    hold = false;
    candidate = count ? 0 : -1;
}
void scan_engine_stop(void)
{
    active = hold = false;
    candidate = -1;
}
bool scan_engine_active(void)
{
    return active;
}
void scan_engine_next(void)
{
    hold = false;
    if (count)
        candidate = (candidate + 1) % count;
}
void scan_engine_skip(void)
{
    scan_engine_next();
}
void scan_engine_hold(bool h)
{
    hold = active && h;
}
bool scan_engine_manual_hold(void)
{
    return hold;
}
int scan_engine_candidate(void)
{
    return candidate;
}
int scan_engine_get_hang_ms(void)
{
    return hang;
}
int scan_engine_get_zone(void)
{
    return zone;
}
void scan_engine_set_zone(int z)
{
    zone = z;
}
scan_src_t scan_engine_get_source(void)
{
    return source;
}
void scan_engine_set_source(scan_src_t s)
{
    source = s;
}
void scan_engine_get_band(uint32_t *a, uint32_t *b, uint32_t *s)
{
    if (a)
        *a = lo;
    if (b)
        *b = hi;
    if (s)
        *s = step;
}
bool scan_engine_set_band(uint32_t a, uint32_t b, uint32_t s)
{
    lo = a;
    hi = b;
    step = s;
    return true;
}
void scan_engine_status(char *s, size_t n)
{
    snprintf(s, n, "%s / HOST CONTROL FIXTURE",
             active ? (count ? "SCANNING" : "NO SAVED CHANNELS") : "OFF");
}

void scan_channels_clear(void)
{
    count = 0;
    scan_engine_stop();
}

int scan_engine_get_threshold_pct(void){return threshold;}
void scan_engine_set_threshold_pct(int v){threshold=v<1?1:v>100?100:v;}
void scan_engine_set_hang_ms(int v){hang=v<0?0:v>30000?30000:v;}
/* The clamping the engine itself applies, so the UI is exercised against the
   same refusals on the host as on the board. */
static int priority_ms, autosq_floor, autosq_margin = 4;
void scan_engine_set_priority_ms(int ms)
{
    if (ms > 0 && ms < 500) ms = 500;
    if (ms > 60000) ms = 60000;
    priority_ms = ms > 0 ? ms : 0;
}
int  scan_engine_get_priority_ms(void) { return priority_ms; }
void scan_engine_autosquelch(int margin)
{
    if (margin >= 0) autosq_margin = margin;
    /* No receiver here, so the sweep cannot run; report a plausible floor so
       the row that shows it has something to show. */
    autosq_floor = 12;
}
int scan_engine_autosquelch_floor(void) { return autosq_floor; }

/* No radio, so no stops, but for LSSIM_SCAN_STOPS=1 and the tests: made-up ones. */
static scan_stop_t stops[SCAN_STOPS_MAX];
static int stops_n;
void lssim_scan_stops(const scan_stop_t *s, int n)
{
    stops_n = n > SCAN_STOPS_MAX ? SCAN_STOPS_MAX : n;
    if (stops_n > 0) memcpy(stops, s, sizeof(*s) * (size_t)stops_n);
}
int scan_engine_stops(scan_stop_t *out, int max)
{
    int n = stops_n < max ? stops_n : max;
    if (n > 0) memcpy(out, stops, sizeof(*out) * (size_t)n);
    return n;
}

static int seek_dir;
bool scan_engine_seek(uint32_t from, uint32_t step_hz, int dir, uint32_t low, uint32_t high)
{ (void)from; (void)step_hz; (void)low; (void)high; seek_dir=dir; active=true; return true; }
int scan_engine_seek_direction(void) { return active ? seek_dir : 0; }
static uint32_t fm_step;
uint32_t settings_get_fm_step(void) { return fm_step; }
void settings_set_fm_step(uint32_t hz) { fm_step=hz; }

bool scan_engine_audio_open(void) { return !active || hold; }

static uint32_t p25_step;
uint32_t settings_get_p25_step(void) { return p25_step; }
void settings_set_p25_step(uint32_t hz) { p25_step=hz; }
