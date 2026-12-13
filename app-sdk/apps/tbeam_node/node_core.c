/* NODE core: line joining, event parsing and advert reading. See node.h.
 * Pure C: only string.h and stdio's snprintf, so the same file builds into
 * the .lap and into the host test. */
#include "node.h"
#include <stdio.h>
#include <string.h>

/* 6c730001-4e4f-4445-8000-4c616b655368, little endian; CMD ...0002, EVT ...0003. */
#define NODE_UUID_LE(x) { 0x68, 0x53, 0x65, 0x6b, 0x61, 0x4c, 0x00, 0x80, 0x45, 0x44, 0x4f, 0x4e, (x), 0x00, 0x73, 0x6c }
const uint8_t NODE_UUID_SERVICE[16] = NODE_UUID_LE(0x01);
const uint8_t NODE_UUID_CMD[16] = NODE_UUID_LE(0x02);
const uint8_t NODE_UUID_EVT[16] = NODE_UUID_LE(0x03);

static const char *const JOB_NAMES[] = {
    "idle", "watch", "survey", "census", "mesh", "app", "replay", "pagers", "meters"
};
static const char *const ALERT_NAMES[] = { "FLOCK", "POLICE", "TRACKER FOLLOWING", "OTHER" };
static const char *const ALERT_TOKENS[] = { "flock", "police", "tracker-follow" };
static bool uint_field(const char *s, uint32_t *out);

/* ---- small text helpers -------------------------------------------------- */

static bool is_space(char c) { return c == ' ' || c == '\t'; }

/* Copy the next space-separated word; false at the end of the line. */
static bool word(const char **p, char *out, size_t cap)
{
    const char *s = *p;
    while (*s && is_space(*s)) s++;
    if (!*s) { if (cap) out[0] = 0; *p = s; return false; }
    size_t n = 0;
    while (*s && !is_space(*s)) {
        if (n + 1 < cap) out[n++] = *s;
        s++;
    }
    if (cap) out[n] = 0;
    *p = s;
    return true;
}
/* What is left after one separating space (a name or SSID may hold spaces). */
static const char *rest(const char *p)
{
    if (*p && is_space(*p)) p++;
    return p;
}
static void copy(char *out, size_t cap, const char *s)
{
    if (!cap) return;
    size_t n = 0;
    while (s && s[n] && n + 1 < cap) { out[n] = s[n]; n++; }
    out[n] = 0;
}
/* key=value anywhere in the line, the value up to the next space. */
static bool kv(const char *line, const char *key, char *out, size_t cap)
{
    const size_t k = strlen(key);
    for (const char *s = line; *s; s++) {
        if ((s == line || is_space(s[-1])) && !strncmp(s, key, k) && s[k] == '=') {
            const char *v = s + k + 1;
            word(&v, out, cap);
            return true;
        }
    }
    if (cap) out[0] = 0;
    return false;
}

bool node_num(const char *s, double *out)
{
    if (!s) return false;
    while (is_space(*s)) s++;
    bool neg = false;
    if (*s == '-' || *s == '+') { neg = *s == '-'; s++; }
    if (!((*s >= '0' && *s <= '9') || (*s == '.' && s[1] >= '0' && s[1] <= '9'))) return false;
    double v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10.0 + (double)(*s++ - '0');
    if (*s == '.') {
        double f = 0.1;
        for (s++; *s >= '0' && *s <= '9'; s++, f *= 0.1) v += (double)(*s - '0') * f;
    }
    *out = neg ? -v : v;
    return true;
}
static float numf(const char *s, float fallback)
{
    double v;
    return node_num(s, &v) ? (float)v : fallback;
}
static long numl(const char *s, long fallback)
{
    double v;
    if (!node_num(s, &v)) return fallback;
    return (long)(v < 0 ? v - 0.5 : v + 0.5);
}
/* A whole number of Hz, which may be past 2^31. */
static bool hz_of(const char *s, uint32_t *out)
{
    double v;
    if (!node_num(s, &v) || v < 0 || v > 4294967295.0) return false;
    *out = (uint32_t)(v + 0.5);
    return true;
}
static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
/* Hex text to bytes; how many whole bytes. */
static int unhex(const char *s, uint8_t *out, int cap)
{
    int n = 0;
    while (n < cap) {
        const int a = hexv(s[0]), b = a < 0 ? -1 : hexv(s[1]);
        if (a < 0 || b < 0) break;
        out[n++] = (uint8_t)(a << 4 | b);
        s += 2;
    }
    return n;
}

bool node_mac(const char *s, uint8_t out[6])
{
    int n = 0;
    while (*s && n < 6) {
        if (*s == ':' || *s == '-') { s++; continue; }
        const int a = hexv(s[0]), b = a < 0 ? -1 : hexv(s[1]);
        if (a < 0 || b < 0) return false;
        out[n++] = (uint8_t)(a << 4 | b);
        s += 2;
    }
    return n == 6;
}

void node_fmt_mhz(char *out, size_t cap, uint32_t hz)
{
    char frac[8];
    snprintf(frac, sizeof(frac), "%06lu", (unsigned long)(hz % 1000000u));
    int k = 6;
    while (k > 3 && frac[k - 1] == '0') k--;           /* at least kHz: 851.012 */
    frac[k] = 0;
    snprintf(out, cap, "%lu.%s", (unsigned long)(hz / 1000000u), frac);
}

void node_fmt_heard(char *out, size_t cap, int local_s, uint32_t now, uint32_t at)
{
    const uint32_t age = (now - at) / 1000u;
    if (local_s < 0) {
        snprintf(out, cap, "%lus ago", (unsigned long)age);
        return;
    }
    const unsigned then = ((unsigned)local_s + 86400u - age % 86400u) % 86400u;
    snprintf(out, cap, "%02u:%02u:%02u", then / 3600u, then / 60u % 60u, then % 60u);
}

int node_freqs(const char *text, uint32_t *hz, int max)
{
    int n = 0;
    const char *s = text;
    while (*s) {
        while (*s == ' ' || *s == ',' || *s == ';' || *s == '\t') s++;
        if (!*s) break;
        double v;
        if (!node_num(s, &v) || v <= 0 || v > 4000.0) return -1;
        if (n < max) hz[n++] = (uint32_t)(v * 1e6 + 0.5);
        while (*s && *s != ' ' && *s != ',' && *s != ';' && *s != '\t') s++;
    }
    return n;
}

const char *node_job_name(int job)
{
    return job >= NODE_JOB_IDLE && job <= NODE_JOB_METERS ? JOB_NAMES[job] : "?";
}

/* ---- joining ------------------------------------------------------------- */

void node_rx_reset(node_rx_t *rx)
{
    rx->n = 0;
    rx->skipping = false;
}

void node_rx_feed(node_rx_t *rx, const uint8_t *data, size_t len, node_line_fn fn, void *ctx)
{
    for (size_t i = 0; i < len; i++) {
        const char c = (char)data[i];
        if (c == '\n') {
            if (!rx->skipping && rx->n) {
                rx->buf[rx->n] = 0;
                rx->lines++;
                if (fn) fn(rx->buf, ctx);
            }
            rx->n = 0;
            rx->skipping = false;
            continue;
        }
        if (c == '\r' || rx->skipping) continue;
        if (rx->n >= NODE_LINE_MAX - 1) {              /* too long: drop it whole */
            rx->skipping = true;
            rx->overflows++;
            rx->n = 0;
            continue;
        }
        rx->buf[rx->n++] = c >= 32 && c < 127 ? c : '.';
    }
}

/* ---- the model ------------------------------------------------------------- */

void node_init(node_t *n)
{
    memset(n, 0, sizeof(*n));
    n->bat_v = n->pa_c = -1000.0f;
}

void node_watch_set(node_t *n, const uint32_t *hz, int count)
{
    if (count > NODE_WATCH_MAX) count = NODE_WATCH_MAX;
    memset(n->chan, 0, sizeof(n->chan));
    n->nchan = count < 0 ? 0 : count;
    for (int i = 0; i < n->nchan; i++) n->chan[i].hz = hz[i];
    n->ws_passes = n->ws_count = 0;
    n->ws_ms_pass = n->ws_ms_dwell = 0;
    n->ca_head = n->ca_n = 0;
}

void node_survey_clear(node_t *n, bool peaks_only)
{
    memset(n->sv_peak, 0, sizeof(n->sv_peak));
    n->sp_have = false;
    if (peaks_only) return;
    memset(n->sv_cur, 0, sizeof(n->sv_cur));
    n->sv_lines = n->sv_passes = 0;
}

void node_census_clear(node_t *n, uint32_t hz)
{
    n->census_hz = hz;
    n->xt_head = n->xt_n = 0;
    n->xt_total = 0;
}

void node_wardrive_clear(node_t *n)
{
    n->wf_lines = n->bl_lines = n->dt_lines = 0;
    n->wf_unique = n->bl_unique = 0;
    memset(n->wf_per_ch, 0, sizeof(n->wf_per_ch));
    n->wf_head = n->wf_n = n->bl_head = n->bl_n = 0;
    n->ntrk = 0;
}

static void log_line(node_t *n, const char *line, int kind, uint32_t now)
{
    n->log_head = (n->log_head + 1) % NODE_LOG;
    copy(n->log[n->log_head].text, NODE_LOG_W, line);
    n->log[n->log_head].kind = (uint8_t)kind;
    n->log[n->log_head].at = now;
    if (n->log_n < NODE_LOG) n->log_n++;
}

static int chan_of(node_t *n, uint32_t hz, bool add)
{
    int best = -1;
    uint32_t err = 0;
    for (int i = 0; i < n->nchan; i++) {
        const uint32_t d = n->chan[i].hz > hz ? n->chan[i].hz - hz : hz - n->chan[i].hz;
        if (d <= 1000 && (best < 0 || d < err)) { best = i; err = d; }
    }
    if (best >= 0 || !add) return best;
    if (n->nchan >= NODE_WATCH_MAX) return -1;     /* started elsewhere: take it on */
    memset(&n->chan[n->nchan], 0, sizeof(n->chan[0]));
    n->chan[n->nchan].hz = hz;
    return n->nchan++;
}

/* A set of addresses: true when it was new. Linear: 512 x 6 bytes at most
   once a line, well inside a frame. */
static bool remember(uint8_t (*set)[6], uint16_t *count, const uint8_t a[6], int *at)
{
    for (int i = 0; i < *count; i++)
        if (!memcmp(set[i], a, 6)) { if (at) *at = i; return false; }
    if (*count >= NODE_SEEN) { if (at) *at = -1; return true; }   /* full: counted no further */
    memcpy(set[*count], a, 6);
    if (at) *at = *count;
    (*count)++;
    return true;
}

static void parse_hi(node_t *n, const char *line)
{
    n->have_hi = true;
    kv(line, "name", n->name, sizeof(n->name));
    kv(line, "fw", n->fw, sizeof(n->fw));
    kv(line, "mac", n->mac, sizeof(n->mac));
    kv(line, "radio", n->radio, sizeof(n->radio));
    kv(line, "lr", n->lr, sizeof(n->lr));
    kv(line, "caps", n->caps, sizeof(n->caps));
    kv(line, "spi_khz", n->spi_khz, sizeof(n->spi_khz));
    kv(line, "session_khz", n->session_khz, sizeof(n->session_khz));
}

static int job_id(const char *s)
{
    if (s[0] >= '0' && s[0] <= '0' + NODE_JOB_METERS && !s[1]) return s[0] - '0';
    for (int i = NODE_JOB_WATCH; i <= NODE_JOB_METERS; i++) {
        size_t len = strlen(JOB_NAMES[i]);
        if (!strncmp(s, JOB_NAMES[i], len) && (!s[len] || s[len] == ':')) return i;
    }
    return NODE_JOB_IDLE;
}

static void parse_st(node_t *n, const char *line, uint32_t now)
{
    n->have_st = true;
    n->st_at = now;
    kv(line, "up", n->up, sizeof(n->up));
    n->st_has_uptime = uint_field(n->up, &n->st_uptime_s);
    kv(line, "job", n->job, sizeof(n->job));
    kv(line, "wd", n->wd, sizeof(n->wd));
    kv(line, "bat", n->bat, sizeof(n->bat));
    kv(line, "pa", n->pa, sizeof(n->pa));
    kv(line, "heap", n->heap, sizeof(n->heap));
    kv(line, "psram", n->psram, sizeof(n->psram));
    kv(line, "gps", n->gps, sizeof(n->gps));
    kv(line, "ev", n->ev, sizeof(n->ev));
    n->job_id = job_id(n->job);
    n->wd_on = n->wd[0] == '1' || !strcmp(n->wd, "on");
    if (!n->wd_on) n->wd_mode = NODE_WD_OFF;
    else if (n->wd_mode == NODE_WD_OFF) n->wd_mode = NODE_WD_UNKNOWN;
    double v;
    n->bat_v = node_num(n->bat, &v) ? (float)(v > 100.0 ? v / 1000.0 : v) : -1000.0f;   /* mV or V */
    n->pa_c = node_num(n->pa, &v) ? (float)v : -1000.0f;
}

static void parse_gp(node_t *n, const char *line)
{
    const char *p = line + 2;
    char w[24];
    n->gp_have = true;
    word(&p, w, sizeof(w));
    if (!strcmp(w, "nofix")) {
        char t[16];
        n->gp_fix = false;
        if (kv(line, "sats", t, sizeof(t))) n->gp_sats = (int)numl(t, 0);
        kv(line, "utc", n->gp_utc, sizeof(n->gp_utc));
        return;
    }
    double lat, lon;
    char b[24];
    if (!node_num(w, &lat) || !word(&p, b, sizeof(b)) || !node_num(b, &lon)) { n->gp_fix = false; return; }
    n->gp_fix = true;
    n->gp_lat = lat;
    n->gp_lon = lon;
    if (word(&p, b, sizeof(b))) n->gp_alt = numf(b, 0);
    if (word(&p, b, sizeof(b))) n->gp_sats = (int)numl(b, 0);
    if (word(&p, b, sizeof(b))) n->gp_hdop = numf(b, 0);
    if (word(&p, b, sizeof(b))) copy(n->gp_utc, sizeof(n->gp_utc), b);
}

static int parse_ca(node_t *n, const char *line, uint32_t now, node_ev_t *ev)
{
    const char *p = line + 2;
    char w[24], a[16], b[16], tk[16];
    uint32_t hz;
    if (!word(&p, w, sizeof(w)) || !hz_of(w, &hz) || !word(&p, w, sizeof(w))) return NL_BAD;
    const bool on = !strcmp(w, "on");
    if (!on && strcmp(w, "off")) return NL_BAD;
    word(&p, a, sizeof(a));
    word(&p, b, sizeof(b));
    if (!word(&p, tk, sizeof(tk))) tk[0] = 0;
    const int i = chan_of(n, hz, true);
    ev->index = i;
    n->ca_count++;
    n->ca_head = (n->ca_head + 1) % NODE_CA_LOG;
    node_ca_t *r = &n->ca_log[n->ca_head];
    r->hz = hz;
    r->on = on;
    r->db = numf(on ? a : b, 0);
    r->dbfs = on ? numf(b, 0) : 0;
    r->ms = on ? 0 : (uint32_t)numl(a, 0);
    r->at = now;
    if (!tk[0] || !hz_of(tk, &r->node_ms)) r->node_ms = 0;   /* whole number past 2^31 */
    if (n->ca_n < NODE_CA_LOG) n->ca_n++;
    if (i < 0) return on ? NL_CA_ON : NL_CA_OFF;
    node_chan_t *c = &n->chan[i];
    if (on) {
        c->on = true;
        c->keyups++;
        c->on_at = now;
        c->db = numf(a, 0);
        c->dbfs = numf(b, c->dbfs);
        c->peak_db = c->db;
        c->hist[NODE_HIST - 1] = 1;
        return NL_CA_ON;
    }
    c->on = false;
    c->last_ms = (uint32_t)numl(a, 0);
    c->peak_db = numf(b, c->peak_db);
    c->hist[NODE_HIST - 1] = 1;                     /* it was up in this slot */
    return NL_CA_OFF;
}

/* WS <passes> <ms>/pass <ms>/dwell <hz>:<dB_over>:<floor_dBFS> ...
   One WS a slot: the history moves on here, so it moves only when the node
   reports, never by itself. */
static void parse_ws(node_t *n, const char *line)
{
    const char *p = line + 2;
    char w[40];
    if (word(&p, w, sizeof(w))) n->ws_passes = (uint32_t)numl(w, 0);
    if (word(&p, w, sizeof(w))) n->ws_ms_pass = numf(w, 0);
    if (word(&p, w, sizeof(w))) n->ws_ms_dwell = numf(w, 0);
    n->ws_count++;
    for (int i = 0; i < n->nchan; i++) {
        node_chan_t *c = &n->chan[i];
        memmove(c->hist, c->hist + 1, NODE_HIST - 1);
        c->hist[NODE_HIST - 1] = c->on;
    }
    while (word(&p, w, sizeof(w))) {
        char *c1 = strchr(w, ':');
        if (!c1) continue;
        *c1 = 0;
        char *c2 = strchr(c1 + 1, ':');
        if (c2) *c2 = 0;
        uint32_t hz;
        if (!hz_of(w, &hz)) continue;
        const int i = chan_of(n, hz, true);
        if (i < 0) continue;
        n->chan[i].db = numf(c1 + 1, 0);
        if (c2) n->chan[i].floor_dbfs = numf(c2 + 1, 0);
    }
}

static void parse_sv(node_t *n, const char *line)
{
    const char *p = line + 2;
    char w[24];
    uint32_t lo, hi;
    if (!word(&p, w, sizeof(w)) || !hz_of(w, &lo) || !word(&p, w, sizeof(w)) || !hz_of(w, &hi)) return;
    if (!word(&p, w, sizeof(w))) return;
    const long first = numl(w, -1);
    if (first < 0 || first >= NODE_SV_COLS) return;
    if (lo != n->sv_lo || hi != n->sv_hi) {             /* a new span: old peaks mean nothing */
        n->sv_lo = lo;
        n->sv_hi = hi;
        node_survey_clear(n, false);
    }
    while (*p && is_space(*p)) p++;
    uint8_t col[64];
    const int got = unhex(p, col, (int)(NODE_SV_COLS - first < 64 ? NODE_SV_COLS - first : 64));
    for (int i = 0; i < got; i++) {
        n->sv_cur[first + i] = col[i];
        if (col[i] > n->sv_peak[first + i]) n->sv_peak[first + i] = col[i];
    }
    n->sv_lines++;
    if (first + got >= NODE_SV_COLS) n->sv_passes++;
}

static void parse_sp(node_t *n, const char *line)
{
    const char *p = line + 2;
    char w[24];
    if (!word(&p, w, sizeof(w)) || !hz_of(w, &n->sp_hz)) return;
    if (word(&p, w, sizeof(w))) n->sp_dbfs = numf(w, 0);
    if (word(&p, w, sizeof(w))) n->sp_ms = numf(w, 0);
    if (word(&p, w, sizeof(w))) n->sp_steps = (uint32_t)numl(w, 0);
    n->sp_have = true;
}

/* XT t_s abs_hz off_hz p2_off_hz p2_db width_hz dur_ms rise_us pwr_db n */
static bool parse_xt(node_t *n, const char *line)
{
    const char *p = line + 2;
    char f[10][20];
    int k = 0;
    while (k < 10 && word(&p, f[k], sizeof(f[k]))) k++;
    if (k < 9) return false;
    node_xt_t x;
    x.t_s = numf(f[0], 0);
    if (!hz_of(f[1], &x.abs_hz)) x.abs_hz = 0;
    x.off_hz = (int32_t)numl(f[2], 0);
    x.width_hz = (int32_t)numl(f[5], 0);
    x.dur_ms = numf(f[6], 0);
    x.pwr_db = numf(f[8], 0);
    n->xt_head = (n->xt_head + 1) % NODE_XT;
    n->xt[n->xt_head] = x;
    if (n->xt_n < NODE_XT) n->xt_n++;
    n->xt_total++;
    return true;
}

static void parse_fb(node_t *n, const char *line)
{
    const char *p = line + 2;
    char w[8];
    if (!word(&p, w, sizeof(w))) return;
    const long row = numl(w, -1);
    if (row < 0 || row > 15) return;
    while (*p && is_space(*p)) p++;
    uint8_t b[64];
    const int got = unhex(p, b, 64);
    memcpy(&n->fb[row / 2][(row % 2) * 64], b, (size_t)got);
    n->fb_rows |= (uint16_t)(1u << row);
    if (n->fb_rows == 0xFFFF) n->fb_serial++;
}

static int parse_wf(node_t *n, const char *line, const node_pos_t *pos, node_ev_t *ev)
{
    const char *p = line + 2;
    char w[24];
    node_wf_t r;
    memset(&r, 0, sizeof(r));
    if (!word(&p, w, sizeof(w)) || !node_mac(w, r.bssid)) return NL_BAD;
    if (!word(&p, w, sizeof(w))) return NL_BAD;
    r.rssi = (int8_t)numl(w, -127);
    if (!word(&p, w, sizeof(w))) return NL_BAD;
    r.ch = (uint8_t)numl(w, 0);
    word(&p, r.auth, sizeof(r.auth));
    copy(r.ssid, sizeof(r.ssid), rest(p));
    if (pos && pos->ok) { r.has_pos = true; r.lat = pos->lat; r.lon = pos->lon; }
    n->wf_lines++;
    int at;
    ev->fresh = remember(n->wf_seen, &n->wf_unique, r.bssid, &at);
    if (ev->fresh && at >= 0) {
        n->wf_seen_ch[at] = r.ch;
        n->wf_per_ch[r.ch >= 1 && r.ch <= NODE_WF_CH ? r.ch : 0]++;
    }
    n->wf_head = (n->wf_head + 1) % NODE_RECENT;
    n->wf[n->wf_head] = r;
    if (n->wf_n < NODE_RECENT) n->wf_n++;
    ev->index = n->wf_head;
    return NL_WF;
}

static int parse_bl(node_t *n, const char *line, const node_pos_t *pos, node_ev_t *ev)
{
    const char *p = line + 2;
    char w[24];
    node_bl_t r;
    memset(&r, 0, sizeof(r));
    if (!word(&p, w, sizeof(w)) || !node_mac(w, r.addr)) return NL_BAD;
    word(&p, w, sizeof(w));                            /* atype */
    if (!word(&p, w, sizeof(w))) return NL_BAD;
    r.rssi = (int8_t)numl(w, -127);
    word(&p, r.kind, sizeof(r.kind));
    copy(r.name, sizeof(r.name), rest(p));
    if (pos && pos->ok) { r.has_pos = true; r.lat = pos->lat; r.lon = pos->lon; }
    n->bl_lines++;
    ev->fresh = remember(n->bl_seen, &n->bl_unique, r.addr, NULL);
    n->bl_head = (n->bl_head + 1) % NODE_RECENT;
    n->bl[n->bl_head] = r;
    if (n->bl_n < NODE_RECENT) n->bl_n++;
    ev->index = n->bl_head;
    return NL_BL;
}

/* DT tracker <addr> <kind> seen=<min>m n=<count> rssi=<r> [moved=<m>] */
static int parse_dt(node_t *n, const char *line, uint32_t now, const node_pos_t *pos, node_ev_t *ev)
{
    const char *p = line + 2;
    char w[24], v[16];
    uint8_t a[6];
    if (!word(&p, w, sizeof(w)) || strcmp(w, "tracker")) return NL_OTHER;
    if (!word(&p, w, sizeof(w)) || !node_mac(w, a)) return NL_BAD;
    int i = 0;
    while (i < n->ntrk && memcmp(n->trk[i].addr, a, 6)) i++;
    ev->fresh = i == n->ntrk;
    if (i == n->ntrk) {
        if (n->ntrk < NODE_TRACKERS) n->ntrk++;
        else {                                          /* full: the stalest goes */
            i = 0;
            for (int k = 1; k < n->ntrk; k++) if (n->trk[k].at_ms < n->trk[i].at_ms) i = k;
        }
        memset(&n->trk[i], 0, sizeof(n->trk[i]));
        memcpy(n->trk[i].addr, a, 6);
        n->trk[i].moved = -1;
    }
    node_tracker_t *t = &n->trk[i];
    word(&p, t->kind, sizeof(t->kind));
    if (kv(line, "seen", v, sizeof(v))) t->seen_min = (int)numl(v, 0);
    if (kv(line, "n", v, sizeof(v))) t->count = (int)numl(v, 0);
    if (kv(line, "rssi", v, sizeof(v))) t->rssi = (int)numl(v, -127);
    if (kv(line, "moved", v, sizeof(v))) t->moved = (int)numl(v, -1);
    t->at_ms = now;
    t->reports++;
    if (pos && pos->ok) { t->has_pos = true; t->lat = pos->lat; t->lon = pos->lon; }
    n->dt_lines++;
    ev->index = i;
    return NL_DT;
}

static bool uint_field(const char *s, uint32_t *out)
{
    uint32_t value = 0;
    if (!*s) return false;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return false;
        const uint32_t digit = (uint32_t)(*s - '0');
        if (value > (UINT32_MAX - digit) / 10u) return false;
        value = value * 10u + digit;
    }
    *out = value;
    return true;
}

static bool next_uint(const char **p, uint32_t *out)
{
    char text[12];
    return word(p, text, sizeof(text)) && uint_field(text, out);
}

static bool keyed_uint(const char *p, const char *key, uint32_t *out)
{
    char text[12];
    return kv(p, key, text, sizeof(text)) && uint_field(text, out);
}

static bool signed_field(const char *s, int *out)
{
    bool neg = *s == '-';
    uint32_t value;
    if (!uint_field(s + neg, &value) || value > 32767u) return false;
    *out = neg ? -(int)value : (int)value;
    return true;
}

/* Move the updated row to the front, evicting the oldest when full. */
static void recent_put(void *rows, size_t size, int *count, int cap, int index, const void *row)
{
    if (index == *count) {
        if (*count < cap) (*count)++;
        else index--;
    }
    memmove((char *)rows + size, rows, size * (size_t)index);
    memcpy(rows, row, size);
}

const char *node_alert_name(int category)
{
    return ALERT_NAMES[category >= NODE_WA_FLOCK && category < NODE_WA_CLASSES ? category : NODE_WA_OTHER];
}

#define MINUTE_MS 60000u

static void history_hit(node_history_t *h, uint32_t at, uint32_t now)
{
    const uint32_t age = now - at, into_minute = now % MINUTE_MS;
    if (age >= NODE_MINUTES * MINUTE_MS) return;
    const uint32_t back = (age + MINUTE_MS - 1 - into_minute) / MINUTE_MS;
    if (back >= NODE_MINUTES) return;
    const uint32_t start = now - into_minute - back * MINUTE_MS;
    int oldest = 0;
    for (int i = 0; i < NODE_MINUTES; i++) {
        if (h->bin[i].hits && h->bin[i].at_ms == start) {
            h->bin[i].hits++;
            return;
        }
        if (!h->bin[i].hits ||
            (h->bin[oldest].hits && now - h->bin[i].at_ms > now - h->bin[oldest].at_ms))
            oldest = i;
    }
    h->bin[oldest].at_ms = start;
    h->bin[oldest].hits = 1;
}

void node_history_read(const node_history_t *h, uint32_t now, float out[NODE_MINUTES])
{
    memset(out, 0, sizeof(*out) * NODE_MINUTES);
    const uint32_t minute = now - now % MINUTE_MS;
    for (int i = 0; i < NODE_MINUTES; i++) {
        const uint32_t age = (minute - h->bin[i].at_ms) / MINUTE_MS;
        if (age < NODE_MINUTES && h->bin[i].hits)
            out[NODE_MINUTES - 1 - age] = (float)h->bin[i].hits;
    }
}

/* ST's uptime is rounded to seconds. Use it only while fresh, and use the
   receipt when the event is ahead of that estimate or belongs to another boot. */
static uint32_t node_at(const node_t *n, uint32_t now, uint32_t uptime_ms, uint32_t limit)
{
    if (!n->st_has_uptime || now - n->st_at > 45000u) return now;
    const uint32_t expected = n->st_uptime_s * 1000u + (now - n->st_at);
    const int32_t age = (int32_t)(expected - uptime_ms);
    return age > 0 && (uint32_t)age <= limit ? now - (uint32_t)age : now;
}

static int parse_wa(node_t *n, const char *p, uint32_t now, node_ev_t *ev)
{
    node_alert_t row = {0};
    char category[20], radio[8], addr[20], text[24];
    int best;
    if (!word(&p, category, sizeof(category)) || !word(&p, radio, sizeof(radio)) ||
        !word(&p, addr, sizeof(addr)) || !node_mac(addr, row.addr) ||
        !word(&p, row.signature, sizeof(row.signature)) ||
        !keyed_uint(p, "first", &row.first) || !keyed_uint(p, "last", &row.last) ||
        row.last < row.first || !keyed_uint(p, "n", &row.count) ||
        !kv(p, "best", text, sizeof(text)) || !signed_field(text, &best))
        return NL_BAD;
    while (row.category < NODE_WA_OTHER && strcmp(category, ALERT_TOKENS[row.category])) row.category++;
    row.wifi = !strcmp(radio, "wifi");
    if (!row.wifi && strcmp(radio, "ble")) return NL_BAD;
    row.best = (int16_t)best;
    row.hint = kv(p, "hint", text, sizeof(text)) && !strcmp(text, "unverified");
    kv(p, "pos", row.pos, sizeof(row.pos));
    int i = 0;
    for (; i < n->alerts_n; i++) {
        const node_alert_t *old = &n->alerts[i];
        if (old->category == row.category && old->wifi == row.wifi && !memcmp(old->addr, row.addr, sizeof(row.addr))) break;
    }
    ev->fresh = i == n->alerts_n || n->alerts[i].first != row.first || n->alerts[i].last != row.last;
    if (ev->fresh) {
        const uint32_t span = row.last - row.first;
        row.last_at = node_at(n, now, row.last * 1000u, INT32_MAX);
        row.first_at = row.last_at - (span > INT32_MAX / 1000u ? INT32_MAX : span * 1000u);
        n->alert_classes[row.category]++;
        history_hit(&n->alert_history, row.last_at, now);
    } else {
        row.first_at = n->alerts[i].first_at;
        row.last_at = n->alerts[i].last_at;
    }
    recent_put(n->alerts, sizeof(row), &n->alerts_n, NODE_ALERTS, i, &row);
    n->wd_on = true;
    n->wd_mode = NODE_WD_WATCH;
    return NL_WA;
}

static int base64_digit(char ch)
{
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

static bool page_payload(const char *p, node_page_t *row)
{
    while (is_space(*p)) p++;
    row->kind = *p;
    if (!*p || !strchr("TAN?", *p) || !is_space(p[1])) return false;
    p++;
    while (is_space(*p)) p++;
    const size_t size = strlen(p);
    const size_t want = row->len < NODE_PAGE_TEXT ? row->len : NODE_PAGE_TEXT - 1;
    if (!strcmp(p, "-")) return !want;
    if (!want || row->kind == 'T' || size != (want + 2) / 3 * 4) return false;

    size_t n = 0;
    for (size_t i = 0; i < size; i += 4) {
        unsigned chunk = 0;
        const size_t bytes = want - n < 3 ? want - n : 3;
        for (size_t j = 0; j < 4; j++) {
            const int digit = base64_digit(p[i + j]);
            if (j <= bytes ? digit < 0 : p[i + j] != '=') return false;
            chunk = chunk << 6 | (unsigned)(j <= bytes ? digit : 0);
        }
        for (size_t j = 0; j < bytes; j++) {
            const unsigned ch = chunk >> (16 - 8 * j) & 255u;
            if (!ch || ch > 127) return false;
            row->text[n++] = (char)ch;
        }
    }
    return true;
}

static int parse_pg(node_t *n, const char *p, uint32_t now)
{
    node_page_t row = { .at_ms = now };
    uint32_t rate, func;
    if (!next_uint(&p, &row.capcode) || row.capcode > 2097151u || !next_uint(&p, &rate) ||
        (rate != 512 && rate != 1200 && rate != 2400) || !next_uint(&p, &row.len))
        return NL_BAD;
    row.rate = (uint16_t)rate;
    while (is_space(*p)) p++;
    if (*p) {
        if (!next_uint(&p, &row.hz) || !next_uint(&p, &func) || func > 3 ||
            !next_uint(&p, &row.heard_ms) || !next_uint(&p, &row.utc_date) ||
            !next_uint(&p, &row.utc_s) || row.utc_s >= 86400u) return NL_BAD;
        row.has_meta = true;
        row.function = (uint8_t)func;
        while (is_space(*p)) p++;
        if (*p && !page_payload(p, &row)) return NL_BAD;
    }
    n->page_rates[rate == 512 ? 0 : rate == 1200 ? 1 : 2]++;
    history_hit(&n->page_history, now, now);
    recent_put(n->pages, sizeof(row), &n->pages_n, NODE_PAGES, n->pages_n, &row);
    return NL_PG;
}

static int parse_em(node_t *n, const char *p, uint32_t now)
{
    node_meter_t row = {0};
    if (!word(&p, row.type, sizeof(row.type)) ||
        (strcmp(row.type, "SCM") && strcmp(row.type, "SCM+") && strcmp(row.type, "IDM")) ||
        !word(&p, row.id, sizeof(row.id)) || !word(&p, row.consumption, sizeof(row.consumption)) ||
        !next_uint(&p, &row.heard_ms) || !word(&p, row.per_hour, sizeof(row.per_hour))) return NL_BAD;
    /* lr433_dec assembles a 24-bit SCM counter and 32-bit SCM+/IDM
       counters, big-endian. The wire line already contains decimal. */
    const uint32_t all_ones = !strcmp(row.type, "SCM") ? 0xffffffu : UINT32_MAX;
    row.valid = uint_field(row.consumption, &row.value) && row.value < all_ones;
    if (!row.valid) {
        copy(row.consumption, sizeof(row.consumption), "--");
        copy(row.per_hour, sizeof(row.per_hour), "--");
    } else if (!strcmp(row.per_hour, "-")) copy(row.per_hour, sizeof(row.per_hour), "--");
    row.at_ms = node_at(n, now, row.heard_ms, 45000u);
    int i = 0;
    for (; i < n->meters_n; i++)
        if (!strcmp(n->meters[i].type, row.type) && !strcmp(n->meters[i].id, row.id)) break;
    if (i < n->meters_n) {
        const node_meter_t *old = &n->meters[i];
        /* Ignore replayed samples, and start a fresh series on reset or
           across invalid readings. A genuine unchanged reading adds zero. */
        if (row.heard_ms == old->heard_ms && row.valid == old->valid && row.value == old->value)
            return NL_EM;
        if (row.valid && old->valid && (int32_t)(row.heard_ms - old->heard_ms) > 0 && row.value >= old->value) {
            const int start = old->ndelta == NODE_METER_DELTAS;
            row.ndelta = (uint8_t)(old->ndelta - start);
            memcpy(row.delta, old->delta + start, row.ndelta * sizeof(row.delta[0]));
            row.delta[row.ndelta++] = row.value - old->value;
        }
    }
    recent_put(n->meters, sizeof(row), &n->meters_n, NODE_METERS, i, &row);
    return NL_EM;
}

static bool replay_progress(char *text, uint32_t *done, uint32_t *total)
{
    char *slash = strchr(text, '/');
    if (!slash) return false;
    *slash = 0;
    return uint_field(text, done) && uint_field(slash + 1, total) && *done <= *total && *total <= 8;
}

static bool sub_filename(const char *file)
{
    const char *p = file;
    while (*p && strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-", *p)) p++;
    return p > file && !strcmp(p, ".sub");
}

static int parse_sg(node_t *n, const char *p, uint32_t now)
{
    char op[12];
    if (!word(&p, op, sizeof(op))) return NL_BAD;
    if (!strcmp(op, "heard")) {
        node_capture_t row;
        if (!next_uint(&p, &row.id) || !row.id || !next_uint(&p, &row.hz) || !word(&p, row.mod, sizeof(row.mod)) ||
            (strcmp(row.mod, "ook") && strcmp(row.mod, "fsk")) || !next_uint(&p, &row.baud) ||
            !next_uint(&p, &row.deviation) || !next_uint(&p, &row.edges) ||
            !word(&p, row.protocol, sizeof(row.protocol)) || !*rest(p)) return NL_BAD;
        copy(row.value, sizeof(row.value), rest(p));
        if (strcmp(row.protocol, "OOK") && strcmp(row.protocol, "2-FSK"))
            history_hit(&n->decode_history, now, now);
        int i = 0;
        for (; i < n->captures_n; i++) if (n->captures[i].id == row.id) break;
        recent_put(n->captures, sizeof(row), &n->captures_n, NODE_CAPTURES, i, &row);
    } else if (!strcmp(op, "file") || !strcmp(op, "saved")) {
        node_sub_file_t row;
        uint32_t id;
        char file[34];
        if ((!strcmp(op, "saved") && !next_uint(&p, &id)) || !word(&p, file, sizeof(file)) ||
            strlen(file) >= sizeof(row.file) || !sub_filename(file) || !next_uint(&p, &row.hz) ||
            !word(&p, row.protocol, sizeof(row.protocol)) || !next_uint(&p, &row.edges)) return NL_BAD;
        copy(row.file, sizeof(row.file), file);
        int i = 0;
        for (; i < n->files_n; i++) if (!strcmp(n->files[i].file, row.file)) break;
        recent_put(n->files, sizeof(row), &n->files_n, NODE_SUB_FILES, i, &row);
    } else if (!strcmp(op, "stat")) {
        uint32_t armed, hot, sending, done, total;
        int dbm;
        char text[24];
        if (!keyed_uint(p, "armed", &armed) || !keyed_uint(p, "hot", &hot) ||
            !kv(p, "dbm", text, sizeof(text)) || !signed_field(text, &dbm) ||
            !keyed_uint(p, "sending", &sending) || !kv(p, "repeat", text, sizeof(text)) ||
            !replay_progress(text, &done, &total)) return NL_BAD;
        n->replay.known = true;
        n->replay.armed = armed != 0;
        n->replay.hot = hot != 0;
        n->replay.dbm = dbm;
        n->replay.sending = sending != 0;
        n->replay.done = done;
        n->replay.total = total;
    } else if (!strcmp(op, "latch")) {
        n->replay.known = n->replay.hot = true;
        n->replay.armed = false;
    } else if (!strcmp(op, "disarm") && !strcmp(rest(p), "link")) {
        n->replay.known = true;
        n->replay.armed = false;
    } else if (!strcmp(op, "tx")) {
        char result[24], text[24];
        uint32_t done = 0, total;
        if (!word(&p, result, sizeof(result))) return NL_BAD;
        if (!strcmp(result, "start")) {
            if (!next_uint(&p, &total) || !total || total > 8) return NL_BAD;
        } else {
            if (!strcmp(result, "radio")) {
                if (!word(&p, text, sizeof(text)) || strcmp(text, "error")) return NL_BAD;
                copy(result, sizeof(result), "radio error");
            }
            if (strcmp(result, "repeat") && strcmp(result, "done") && strcmp(result, "stopped") &&
                strcmp(result, "hot") && strcmp(result, "disarmed") && strcmp(result, "nopa") &&
                strcmp(result, "radio error")) return NL_OTHER;
            if (!word(&p, text, sizeof(text)) || !replay_progress(text, &done, &total)) return NL_BAD;
        }
        n->replay.sending = !strcmp(result, "start") || !strcmp(result, "repeat");
        if (n->replay.sending) n->job_id = NODE_JOB_REPLAY;
        else if (n->job_id == NODE_JOB_REPLAY) n->job_id = NODE_JOB_IDLE;
        if (!strcmp(result, "hot") || !strcmp(result, "disarmed")) n->replay.armed = false;
        if (!strcmp(result, "hot")) n->replay.hot = true;
        n->replay.done = done;
        n->replay.total = total;
        copy(n->replay.result, sizeof(n->replay.result), result);
    } else return NL_OTHER;
    return NL_SG;
}

int node_line(node_t *n, const char *line, uint32_t now, const node_pos_t *pos, node_ev_t *ev)
{
    node_ev_t dummy;
    if (!ev) ev = &dummy;
    memset(ev, 0, sizeof(*ev));
    ev->index = -1;
    while (is_space(*line)) line++;
    if (!*line) return ev->kind = NL_NONE;
    n->lines++;
    char tag[8];
    const char *p = line;
    word(&p, tag, sizeof(tag));
    /* Ignore text replies from the older on-demand pager protocol. */
    if (!strcmp(tag, "PGT")) return ev->kind = NL_NONE;
    int k = NL_OTHER;
    if (!strcmp(tag, "HI")) { parse_hi(n, line); k = NL_HI; }
    else if (!strcmp(tag, "PONG")) { n->pong_ms = (uint32_t)numl(p, 0); n->pong_at = now; k = NL_PONG; }
    else if (!strcmp(tag, "ST")) { parse_st(n, line, now); k = NL_ST; }
    else if (!strcmp(tag, "OK")) {
        copy(n->last_ok, sizeof(n->last_ok), rest(p));
        char c[12];
        const char *q = p;
        word(&q, c, sizeof(c));
        if (!strcmp(c, "wd")) {
            word(&q, c, sizeof(c));
            if (!strcmp(c, "off")) { n->wd_on = false; n->wd_mode = NODE_WD_OFF; }
            else if (!strcmp(c, "watch")) { n->wd_on = true; n->wd_mode = NODE_WD_WATCH; }
            else if (!strcmp(c, "on")) {
                n->wd_on = true;
                if (n->wd_mode == NODE_WD_OFF) n->wd_mode = NODE_WD_UNKNOWN;
            }
        }
        else if (!strcmp(c, "stop")) n->job_id = NODE_JOB_IDLE;
        else if (!strcmp(c, "sub")) {
            word(&q, c, sizeof(c));
            if (!strcmp(c, "arm")) {
                char dbm[12];
                if (word(&q, dbm, sizeof(dbm)) && signed_field(dbm, &n->replay.dbm)) {
                    n->replay.known = n->replay.armed = true;
                    n->replay.hot = false;
                }
            } else if (!strcmp(c, "disarm")) {
                n->replay.known = true;
                n->replay.armed = false;
            }
        }
        else if (!strcmp(c, "mesh")) {
            word(&q, c, sizeof(c));
            if (strcmp(c, "arm") && strcmp(c, "disarm")) n->job_id = NODE_JOB_MESH;
        }
        else if (!strcmp(c, "pagers") || !strcmp(c, "meters")) {
            const int job = job_id(c);
            if (word(&q, c, sizeof(c)) && !strcmp(c, "start")) n->job_id = job;
        } else if (job_id(c) > NODE_JOB_IDLE && job_id(c) <= NODE_JOB_MESH) n->job_id = job_id(c);
        k = NL_OK;
    }
    else if (!strcmp(tag, "ER")) { copy(n->last_er, sizeof(n->last_er), rest(p)); k = NL_ER; }
    else if (!strcmp(tag, "JOB")) {                 /* JOB <name> done: the radio job ended */
        char name[12], verb[8];
        if (word(&p, name, sizeof(name)) && word(&p, verb, sizeof(verb)) &&
            !strcmp(verb, "done") && job_id(name) == n->job_id) n->job_id = NODE_JOB_IDLE;
        k = NL_JOB;
    }
    else if (!strcmp(tag, "WF")) k = parse_wf(n, line, pos, ev);
    else if (!strcmp(tag, "BL")) k = parse_bl(n, line, pos, ev);
    else if (!strcmp(tag, "DT")) k = parse_dt(n, line, now, pos, ev);
    else if (!strcmp(tag, "GP")) { parse_gp(n, line); k = NL_GP; }
    else if (!strcmp(tag, "CA")) k = parse_ca(n, line, now, ev);
    else if (!strcmp(tag, "WS")) { parse_ws(n, line); k = NL_WS; }
    else if (!strcmp(tag, "SV")) { parse_sv(n, line); k = NL_SV; }
    else if (!strcmp(tag, "SP")) { parse_sp(n, line); k = NL_SP; }
    else if (!strcmp(tag, "XT")) {
        k = parse_xt(n, line) ? NL_XT : NL_BAD;
        const uint32_t hz = n->xt[n->xt_head].abs_hz;
        if (k == NL_XT && hz >= 433820000u && hz <= 434020000u)
            history_hit(&n->activity_433, now, now);
    }
    else if (!strcmp(tag, "WA")) k = parse_wa(n, p, now, ev);
    else if (!strcmp(tag, "PG")) k = parse_pg(n, p, now);
    else if (!strcmp(tag, "EM")) k = parse_em(n, p, now);
    else if (!strcmp(tag, "SG")) k = parse_sg(n, p, now);
    else if (!strcmp(tag, "FB")) { parse_fb(n, line); k = NL_FB; }
    if (k == NL_BAD) n->bad++;
    if (k != NL_FB && k != NL_SV && k != NL_WS && k != NL_WF && k != NL_BL &&
        k != NL_XT && k != NL_SP && k != NL_PG && k != NL_EM)
        log_line(n, line, k, now);
    return ev->kind = k;
}

/* ---- adverts --------------------------------------------------------------- */

void node_advert(const uint8_t *p, size_t n, node_adv_t *out)
{
    memset(out, 0, sizeof(*out));
    for (size_t j = 0; j < n;) {
        const size_t len = p[j];
        if (!len || j + 1 + len > n) break;
        const uint8_t type = p[j + 1], *v = p + j + 2;
        const size_t vl = len - 1;
        if ((type == 0x06 || type == 0x07) && vl % 16 == 0)
            for (size_t k = 0; k < vl; k += 16)
                if (!memcmp(v + k, NODE_UUID_SERVICE, 16)) out->has_uuid = true;
        if (type == 0x08 || type == 0x09) {
            const size_t m = vl < sizeof(out->name) - 1 ? vl : sizeof(out->name) - 1;
            for (size_t k = 0; k < m; k++) out->name[k] = v[k] >= 32 && v[k] < 127 ? (char)v[k] : '.';
            out->name[m] = 0;
            out->has_name = !strncmp(out->name, "LS-NODE-", 8);
        }
        if (type == 0xFF && vl >= 7 && v[0] == 0xFF && v[1] == 0xFF && v[2] == 'L' && v[3] == 'S') {
            out->has_status = true;
            out->job = v[4];
            out->wd = v[5];
            out->batt = v[6];
        }
        j += len + 1;
    }
    out->node = out->has_uuid || out->has_name || out->has_status;
}
