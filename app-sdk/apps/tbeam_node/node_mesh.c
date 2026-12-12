#include "node_mesh.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void copy_name(char *out, size_t cap, const uint8_t *p, size_t n)
{
    size_t k = 0;
    while (k < n && p[k] && k + 1 < cap) {
        out[k] = p[k] < 0x20 || p[k] == 0x7F ? '?' : (char)p[k];
        k++;
    }
    size_t s = k;
    while (s && ((uint8_t)out[s - 1] & 0xC0) == 0x80) s--;
    if (s && ((uint8_t)out[s - 1] & 0xC0) == 0xC0) {
        const uint8_t lead = (uint8_t)out[s - 1];
        const size_t want = lead >= 0xF0 ? 4u : lead >= 0xE0 ? 3u : 2u;
        if (k - (s - 1) < want) k = s - 1;
    }
    out[k] = 0;
}

static bool mt_decode(const uint8_t *b, size_t n, nm_frame_t *f)
{
    if (n < 16) return false;
    f->to = le32(b);
    f->from = le32(b + 4);
    f->id = le32(b + 8);
    f->hop_limit = b[12] & 7u;
    f->want_ack = (uint8_t)((b[12] >> 3) & 1u);
    f->hop_start = (uint8_t)(b[12] >> 5);
    f->chan_hash = b[13];
    f->hops = f->hop_start && f->hop_start >= f->hop_limit ? (uint8_t)(f->hop_start - f->hop_limit) : (uint8_t)NM_HOPS_UNKNOWN;
    return f->from != 0;
}

static void mc_advert(const uint8_t *p, size_t n, nm_frame_t *f)
{
    if (n < 32 + 4 + 64 + 1) return;
    memcpy(f->key, p, sizeof(f->key));
    f->adv_ts = le32(p + 32);
    const uint8_t *a = p + 100;
    const size_t an = n - 100;
    const uint8_t flags = a[0];
    size_t i = 1;
    if (flags & 0x10u) {
        if (an < i + 8) return;
        const int32_t la = (int32_t)le32(a + i), lo = (int32_t)le32(a + i + 4);
        i += 8;
        if (la || lo) {
            f->has_pos = true;
            f->lat = la / 1e6;
            f->lon = lo / 1e6;
        }
    }
    if (flags & 0x20u) i += 2;
    if (flags & 0x40u) i += 2;
    if (i > an) { f->has_pos = false; return; }
    f->advert = true;
    f->adv_type = (uint8_t)(flags & 0x0Fu);
    if (flags & 0x80u) copy_name(f->name, sizeof(f->name), a + i, an - i);
}

static bool mc_decode(const uint8_t *b, size_t n, nm_frame_t *f)
{
    if (n < 2) return false;
    size_t i = 0;
    const uint8_t h = b[i++];
    f->route = h & 3u;
    f->ptype = (uint8_t)((h >> 2) & 0x0Fu);
    f->ver = (uint8_t)(h >> 6);
    if (f->route == 0 || f->route == 3) i += 4;
    if (i >= n) return false;
    const uint8_t pl = b[i++];
    f->path_count = pl & 63u;
    f->path_size = (uint8_t)((pl >> 6) + 1);
    if (f->path_size == 4 || f->path_count * f->path_size > 64) return false;
    i += (size_t)f->path_count * f->path_size;
    if (i >= n) return false;
    f->hops = f->route == 1 || f->route == 0 ? f->path_count : (uint8_t)NM_HOPS_UNKNOWN;
    if (f->ptype == 4) mc_advert(b + i, n - i, f);
    return true;
}

bool nm_decode(int net, const uint8_t *b, size_t n, nm_frame_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->hops = NM_HOPS_UNKNOWN;
    if (!b || !n) return false;
    out->net = (uint8_t)net;
    if (net == NM_NET_MESHTASTIC) return mt_decode(b, n, out);
    if (net == NM_NET_MESHCORE) return mc_decode(b, n, out);
    out->net = NM_NET_NONE;
    return false;
}

uint64_t nm_node_id(const nm_frame_t *f)
{
    if (!f) return 0;
    if (f->net == NM_NET_MESHTASTIC) return f->from;
    if (f->net != NM_NET_MESHCORE || !f->advert) return 0;
    uint64_t id = 0;
    for (int i = 0; i < 8; i++) id = id << 8 | f->key[i];
    return id;
}

uint16_t nm_crc16(const uint8_t *b, size_t n)
{
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(b[i] << 8);
        for (int k = 0; k < 8; k++) c = c & 0x8000u ? (uint16_t)(c << 1 ^ 0x1021u) : (uint16_t)(c << 1);
    }
    return c;
}

int nm_net_of_tag(const char *tag)
{
    static const char *const MT[] = { "LF", "MF", "SF", "LS", "MS", "SS", "LM" };
    if (!tag) return NM_NET_NONE;
    if (!strcmp(tag, "MC")) return NM_NET_MESHCORE;
    for (size_t i = 0; i < sizeof(MT) / sizeof(MT[0]); i++)
        if (!strcmp(tag, MT[i])) return NM_NET_MESHTASTIC;
    return NM_NET_NONE;
}

static bool is_sp(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static bool tok(const char **p, char *out, size_t cap)
{
    const char *s = *p;
    while (is_sp(*s)) s++;
    size_t k = 0;
    while (*s && !is_sp(*s)) {
        if (k + 1 < cap) out[k++] = *s;
        s++;
    }
    out[k] = 0;
    *p = s;
    return k > 0;
}

static const char *rest(const char *p)
{
    while (is_sp(*p)) p++;
    return p;
}

static bool num_u(const char *t, unsigned long max, unsigned long *v)
{
    if (!*t || *t == '-' || *t == '+') return false;
    char *e;
    const unsigned long x = strtoul(t, &e, 10);
    if (*e || x > max) return false;
    *v = x;
    return true;
}

static bool num_f(const char *t, double *v)
{
    const char *p = t;
    const bool neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    double x = 0, scale = 1;
    bool any = false, dot = false;
    for (; *p; p++) {
        if (*p >= '0' && *p <= '9') {
            any = true;
            if (dot) { scale /= 10; x += (*p - '0') * scale; }
            else x = x * 10 + (*p - '0');
        } else if (*p == '.' && !dot) dot = true;
        else return false;
    }
    if (!any) return false;
    *v = neg ? -x : x;
    return true;
}

static bool mhz_hz(const char *t, uint32_t *hz)
{
    uint64_t whole = 0, frac = 0, div = 1;
    bool any = false, dot = false;
    for (const char *p = t; *p; p++) {
        if (*p >= '0' && *p <= '9') {
            any = true;
            if (!dot) { whole = whole * 10 + (uint64_t)(*p - '0'); if (whole > 4294u) return false; }
            else if (div < 1000000u) { frac = frac * 10 + (uint64_t)(*p - '0'); div *= 10; }
        } else if (*p == '.' && !dot) dot = true;
        else return false;
    }
    if (!any) return false;
    const uint64_t v = whole * 1000000u + frac * (1000000u / div);
    if (!v || v > 0xFFFFFFFFu) return false;
    *hz = (uint32_t)v;
    return true;
}

static int16_t tenths(double v)
{
    const double t = v * 10.0 + (v < 0 ? -0.5 : 0.5);
    return t >= 32767.0 ? (int16_t)32767 : t <= -32767.0 ? (int16_t)-32767 : (int16_t)t;
}

static bool kv(const char *line, const char *key, char *out, size_t cap)
{
    const size_t kl = strlen(key);
    for (const char *p = line; (p = strstr(p, key)) != NULL; p += kl) {
        if ((p == line || is_sp(p[-1])) && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t k = 0;
            while (v[k] && !is_sp(v[k]) && k + 1 < cap) { out[k] = v[k]; k++; }
            out[k] = 0;
            return true;
        }
    }
    return false;
}

static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int unhex(uint8_t *out, size_t want, const char *s)
{
    const size_t n = strlen(s);
    if (n != want * 2) return -1;
    for (size_t i = 0; i < want; i++) {
        const int h = hexv(s[2 * i]), l = hexv(s[2 * i + 1]);
        if (h < 0 || l < 0) return -1;
        out[i] = (uint8_t)(h << 4 | l);
    }
    return (int)want;
}

static void set_text(char *dst, size_t cap, const char *src)
{
    snprintf(dst, cap, "%s", src);
}

void nm_init(nm_t *m)
{
    memset(m, 0, sizeof(*m));
    m->pa_dc = NM_SIG_UNKNOWN;
}

void nm_clear(nm_t *m)
{
    m->frames = m->mt = m->mc = m->dropped = m->sent = m->failed = m->refused = 0;
    m->nheard = 0;
}

nm_send_t *nm_send_begin(nm_t *m, uint16_t len, uint16_t ref, uint32_t now)
{
    nm_send_t *s = &m->sends[m->send_head];
    m->send_head = (m->send_head + 1) % NM_SENDS;
    memset(s, 0, sizeof(*s));
    s->seq = m->tx_seq++;
    s->len = len;
    s->ref = ref;
    s->state = NM_TX_WAIT;
    s->at = now;
    return s;
}

nm_send_t *nm_send_find(nm_t *m, uint16_t seq)
{
    for (int i = 0; i < NM_SENDS; i++)
        if (m->sends[i].state != NM_TX_FREE && m->sends[i].seq == seq) return &m->sends[i];
    return NULL;
}

static int16_t deci(const char *t)
{
    double v;
    return num_f(t, &v) ? tenths(v) : (int16_t)NM_SIG_UNKNOWN;
}

static int line_mr(nm_t *m, const char *p)
{
    char t[8][24];
    for (int i = 0; i < 8; i++) tok(&p, t[i], sizeof(t[i]));
    if (m->asm_on) m->dropped++;
    m->asm_on = false;
    unsigned long seq, hz, len, ms;
    double rssi, snr;
    char *e;
    const unsigned long crc = strtoul(t[6], &e, 16);
    if (!num_u(t[0], 65535, &seq) || !t[1][0] || strlen(t[1]) > 3 || !num_u(t[2], 0xFFFFFFFFul, &hz) ||
        !num_f(t[3], &rssi) || !num_f(t[4], &snr) || !num_u(t[5], NM_FRAME_MAX, &len) || !len ||
        strlen(t[6]) != 4 || *e || !num_u(t[7], 0xFFFFFFFFul, &ms)) {
        m->dropped++;
        return NM_L_DROP;
    }
    nm_rx_t *c = &m->cur;
    c->seq = (uint16_t)seq;
    set_text(c->tag, sizeof(c->tag), t[1]);
    c->net = (uint8_t)nm_net_of_tag(t[1]);
    c->hz = (uint32_t)hz;
    c->rssi_t = tenths(rssi);
    c->snr_t = tenths(snr);
    c->len = (uint16_t)len;
    c->node_ms = (uint32_t)ms;
    m->asm_crc = (uint16_t)crc;
    m->asm_parts = (uint8_t)((len + NM_PART_BYTES - 1) / NM_PART_BYTES);
    m->asm_next = 1;
    m->asm_on = true;
    return NM_L_TAKEN;
}

static int line_md(nm_t *m, const char *p, nm_rx_t *out)
{
    char a[8], b[8], hex[2 * NM_PART_BYTES + 2];
    tok(&p, a, sizeof(a));
    tok(&p, b, sizeof(b));
    tok(&p, hex, sizeof(hex));
    unsigned long seq, k;
    const bool ok = num_u(a, 65535, &seq) && num_u(b, 255, &k) && k;
    if (!m->asm_on) {
        if (ok && k == 1) m->dropped++;
        return NM_L_DROP;
    }
    nm_rx_t *c = &m->cur;
    if (!ok || seq != c->seq || k != m->asm_next) {
        m->dropped++;
        m->asm_on = false;
        return NM_L_DROP;
    }
    const size_t off = (size_t)(k - 1) * NM_PART_BYTES;
    const size_t want = c->len - off < NM_PART_BYTES ? c->len - off : NM_PART_BYTES;
    if (unhex(c->b + off, want, hex) < 0) {
        m->dropped++;
        m->asm_on = false;
        return NM_L_DROP;
    }
    m->asm_next++;
    if (k < m->asm_parts) return NM_L_TAKEN;
    m->asm_on = false;
    if (nm_crc16(c->b, c->len) != m->asm_crc) {
        m->dropped++;
        return NM_L_DROP;
    }
    m->frames++;
    if (c->net == NM_NET_MESHCORE) m->mc++;
    else if (c->net == NM_NET_MESHTASTIC) m->mt++;
    if (out) *out = *c;
    return NM_L_FRAME;
}

static int line_ok_mesh(nm_t *m, const char *p)
{
    char w[24], v[16];
    tok(&p, w, sizeof(w));
    if (!strcmp(w, "arm")) {
        tok(&p, v, sizeof(v));
        const long x = strtol(v, NULL, 10);
        m->dbm = (int8_t)(x < -9 ? -9 : x > 22 ? 22 : x);
        if (kv(p, "pa", v, sizeof(v))) m->pa_dc = deci(v);
        if (!kv(p, "by", m->by, sizeof(m->by))) m->by[0] = 0;
        m->armed = m->have_gate = true;
        m->latched = false;
        m->why[0] = 0;
        return NM_L_GATE;
    }
    if (!strcmp(w, "disarm")) {
        m->armed = false;
        m->have_gate = true;
        set_text(m->why, sizeof(m->why), "disarm");
        return NM_L_GATE;
    }
    set_text(m->preset, sizeof(m->preset), w);
    m->hz = 0;
    m->sf = m->cr = m->sync = 0;
    m->bw_khz = m->pre = 0;
    if (tok(&p, v, sizeof(v))) mhz_hz(v, &m->hz);
    unsigned long x;
    while (tok(&p, v, sizeof(v))) {
        if (!strncmp(v, "sf", 2) && num_u(v + 2, 12, &x)) m->sf = (uint8_t)x;
        else if (!strncmp(v, "bw", 2) && num_u(v + 2, 9999, &x)) m->bw_khz = (uint16_t)x;
        else if (!strncmp(v, "cr", 2) && num_u(v + 2, 8, &x)) m->cr = (uint8_t)x;
        else if (!strncmp(v, "sync=", 5)) m->sync = (uint8_t)strtoul(v + 5, NULL, 16);
        else if (!strncmp(v, "pre=", 4) && num_u(v + 4, 65535, &x)) m->pre = (uint16_t)x;
    }
    m->net = !m->sf ? NM_NET_NONE : !strcmp(m->preset, "MeshCore") ? NM_NET_MESHCORE : NM_NET_MESHTASTIC;
    return NM_L_JOB;
}

static int send_end(nm_t *m, const char *seq_text, int state, const char *why, const char *p, bool refused)
{
    unsigned long seq;
    nm_send_t *s = num_u(seq_text, 65535, &seq) ? nm_send_find(m, (uint16_t)seq) : NULL;
    if (refused) m->refused++;
    else if (state == NM_TX_FAIL) m->failed++;
    if (state == NM_TX_SENT) m->sent++;
    if (!s) return NM_L_SEND;
    s->state = (uint8_t)state;
    if (why) set_text(s->why, sizeof(s->why), why);
    if (state == NM_TX_SENT && p) {
        char a[12], b[12], c[12];
        tok(&p, a, sizeof(a));
        tok(&p, b, sizeof(b));
        tok(&p, c, sizeof(c));
        unsigned long ms;
        if (num_u(b, 0xFFFFFFFFul, &ms)) s->ms = (uint32_t)ms;
        s->dbm = (int8_t)strtol(c, NULL, 10);
    }
    return NM_L_SEND;
}

int nm_line(nm_t *m, const char *line, nm_rx_t *out)
{
    if (!m || !line) return NM_L_NONE;
    const char *p = line;
    char t[8], w[16];
    if (!tok(&p, t, sizeof(t))) return NM_L_NONE;
    if (!strcmp(t, "MR")) return line_mr(m, p);
    if (!strcmp(t, "MD")) return line_md(m, p, out);
    if (!strcmp(t, "OK")) {
        tok(&p, w, sizeof(w));
        if (!strcmp(w, "mesh")) return line_ok_mesh(m, p);
        if (!strcmp(w, "mtx")) {
            char a[12];
            tok(&p, a, sizeof(a));
            unsigned long seq;
            nm_send_t *s = num_u(a, 65535, &seq) ? nm_send_find(m, (uint16_t)seq) : NULL;
            if (s && s->state == NM_TX_WAIT) s->state = NM_TX_QUEUED;
            return NM_L_SEND;
        }
        return NM_L_NONE;
    }
    if (!strcmp(t, "ER")) {
        tok(&p, w, sizeof(w));
        if (!strcmp(w, "mtx")) {
            char a[12];
            tok(&p, a, sizeof(a));
            return send_end(m, a, NM_TX_FAIL, rest(p), NULL, true);
        }
        if (!strcmp(w, "mesh")) {
            const char *r = rest(p);
            set_text(m->why, sizeof(m->why), r);
            if (!strncmp(r, "arm", 3)) {
                m->armed = false;
                m->have_gate = true;
                if (strstr(r, "hot")) m->latched = true;
            }
            return NM_L_ER;
        }
        return NM_L_NONE;
    }
    if (!strcmp(t, "MX")) {
        tok(&p, w, sizeof(w));
        if (!strcmp(w, "stat")) return NM_L_STAT;
        m->have_gate = true;
        if (!strcmp(w, "disarm")) {
            m->armed = false;
            set_text(m->why, sizeof(m->why), rest(p));
            return NM_L_GATE;
        }
        if (!strcmp(w, "latch")) {
            char v[12];
            tok(&p, v, sizeof(v));
            m->armed = false;
            m->latched = true;
            m->pa_dc = deci(v);
            set_text(m->why, sizeof(m->why), "latch");
            return NM_L_GATE;
        }
        char v[16];
        if (kv(line, "armed", v, sizeof(v))) m->armed = v[0] == '1';
        if (kv(line, "dbm", v, sizeof(v))) m->dbm = (int8_t)strtol(v, NULL, 10);
        if (kv(line, "latch", v, sizeof(v))) m->latched = v[0] == '1';
        if (kv(line, "pa", v, sizeof(v))) m->pa_dc = deci(v);
        if (kv(line, "by", v, sizeof(v))) set_text(m->by, sizeof(m->by), v);
        return NM_L_GATE;
    }
    if (!strcmp(t, "MT")) {
        char a[12];
        tok(&p, a, sizeof(a));
        tok(&p, w, sizeof(w));
        if (!strcmp(w, "sent")) return send_end(m, a, NM_TX_SENT, NULL, p, false);
        if (!strcmp(w, "fail")) return send_end(m, a, NM_TX_FAIL, rest(p), NULL, false);
        return NM_L_TAKEN;
    }
    return NM_L_NONE;
}

int nm_tx_lines(uint16_t seq, const uint8_t *b, size_t n, size_t limit, char *out, size_t stride, int max)
{
    static const char HEX[] = "0123456789abcdef";
    const size_t head = sizeof("mtx 65535 255/255 ") - 1;
    if (!b || !n || n > NM_FRAME_MAX || !out || max <= 0 || stride < 2) return -1;
    if (limit > stride - 1) limit = stride - 1;
    if (limit < head + 2) return -1;
    const size_t per = (limit - head) / 2;
    const size_t parts = (n + per - 1) / per;
    if (parts > (size_t)max) return -1;
    for (size_t k = 0; k < parts; k++) {
        char *l = out + k * stride;
        int w = snprintf(l, stride, "mtx %u %u/%u ", (unsigned)seq, (unsigned)(k + 1), (unsigned)parts);
        const size_t off = k * per, cnt = n - off < per ? n - off : per;
        for (size_t i = 0; i < cnt; i++) {
            l[w++] = HEX[b[off + i] >> 4];
            l[w++] = HEX[b[off + i] & 15];
        }
        l[w] = 0;
    }
    return (int)parts;
}

const nm_heard_t *nm_heard_add(nm_t *m, const nm_frame_t *f, int16_t rssi_t, int16_t snr_t, uint32_t now)
{
    const uint64_t id = nm_node_id(f);
    if (!id || (f->net == NM_NET_MESHTASTIC && id == 0xFFFFFFFFu)) return NULL;
    int at = -1;
    for (int i = 0; i < m->nheard; i++)
        if (m->heard[i].net == f->net && m->heard[i].id == id) { at = i; break; }
    nm_heard_t h;
    if (at >= 0) h = m->heard[at];
    else {
        memset(&h, 0, sizeof(h));
        h.net = f->net;
        h.id = id;
        h.hops = NM_HOPS_UNKNOWN;
        at = m->nheard < NM_HEARD ? m->nheard++ : NM_HEARD - 1;
    }
    memmove(&m->heard[1], &m->heard[0], (size_t)at * sizeof(m->heard[0]));
    if (f->name[0]) set_text(h.name, sizeof(h.name), f->name);
    if (f->hops != NM_HOPS_UNKNOWN) h.hops = f->hops;
    h.rssi_t = rssi_t;
    h.snr_t = snr_t;
    h.at = now;
    h.count++;
    m->heard[0] = h;
    return &m->heard[0];
}

int nm_ipc_pack(const nm_ipc_head_t *h, const uint8_t *frame, uint8_t *out)
{
    if (!h || !frame || !out || !h->len || h->len > NM_FRAME_MAX) return -1;
    const size_t parts = ((size_t)h->len + NM_IPC_CHUNK - 1) / NM_IPC_CHUNK;
    if (!h->part || h->part > parts) return -1;
    const size_t off = (size_t)(h->part - 1) * NM_IPC_CHUNK;
    const size_t cnt = h->len - off < NM_IPC_CHUNK ? h->len - off : NM_IPC_CHUNK;
    out[0] = 1;
    out[1] = h->net;
    out[2] = h->part;
    out[3] = (uint8_t)parts;
    put16(out + 4, h->seq);
    put16(out + 6, h->len);
    put32(out + 8, h->hz);
    put16(out + 12, (uint16_t)h->rssi_t);
    put16(out + 14, (uint16_t)h->snr_t);
    memcpy(out + NM_IPC_HEAD, frame + off, cnt);
    return (int)(NM_IPC_HEAD + cnt);
}

bool nm_ipc_unpack(const uint8_t *msg, size_t n, nm_ipc_head_t *h, const uint8_t **chunk, size_t *chunk_len)
{
    if (!msg || !h || n < NM_IPC_HEAD + 1 || n > NM_IPC_DATA || msg[0] != 1) return false;
    memset(h, 0, sizeof(*h));
    h->net = msg[1];
    h->part = msg[2];
    h->parts = msg[3];
    h->seq = le16(msg + 4);
    h->len = le16(msg + 6);
    h->hz = le32(msg + 8);
    h->rssi_t = (int16_t)le16(msg + 12);
    h->snr_t = (int16_t)le16(msg + 14);
    if (!h->len || h->len > NM_FRAME_MAX) return false;
    const size_t parts = ((size_t)h->len + NM_IPC_CHUNK - 1) / NM_IPC_CHUNK;
    if (h->parts != parts || !h->part || h->part > parts) return false;
    const size_t off = (size_t)(h->part - 1) * NM_IPC_CHUNK;
    const size_t cnt = h->len - off < NM_IPC_CHUNK ? h->len - off : NM_IPC_CHUNK;
    if (n != NM_IPC_HEAD + cnt) return false;
    if (chunk) *chunk = msg + NM_IPC_HEAD;
    if (chunk_len) *chunk_len = cnt;
    return true;
}

int nm_join(nm_join_t *j, const nm_ipc_head_t *h, const uint8_t *chunk, size_t chunk_len)
{
    if (h->part == 1) {
        j->on = true;
        j->seq = h->seq;
        j->len = h->len;
        j->net = h->net;
        j->parts = h->parts;
        j->next = 1;
        j->have = 0;
    } else if (!j->on || h->seq != j->seq || h->part != j->next || h->len != j->len || h->net != j->net) {
        j->on = false;
        return NM_J_BAD;
    }
    if (j->have + chunk_len > j->len) { j->on = false; return NM_J_BAD; }
    memcpy(j->b + j->have, chunk, chunk_len);
    j->have = (uint16_t)(j->have + chunk_len);
    j->next++;
    if (h->part < j->parts) return NM_J_MORE;
    j->on = false;
    return j->have == j->len ? NM_J_DONE : NM_J_BAD;
}

int nm_txr_pack(const nm_txr_t *r, uint8_t *out)
{
    if (!r || !out) return -1;
    memset(out, 0, 28);
    out[0] = 1;
    out[1] = r->state;
    put16(out + 2, r->ref);
    put16(out + 4, r->seq);
    out[6] = (uint8_t)r->dbm;
    put32(out + 8, r->ms);
    for (size_t i = 0; i < sizeof(r->why) && r->why[i]; i++) out[12 + i] = (uint8_t)r->why[i];
    return 28;
}

bool nm_txr_unpack(const uint8_t *msg, size_t n, nm_txr_t *r)
{
    if (!msg || !r || n != 28 || msg[0] != 1) return false;
    memset(r, 0, sizeof(*r));
    r->state = msg[1];
    r->ref = le16(msg + 2);
    r->seq = le16(msg + 4);
    r->dbm = (int8_t)msg[6];
    r->ms = le32(msg + 8);
    memcpy(r->why, msg + 12, sizeof(r->why) - 1);
    return true;
}
