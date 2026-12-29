#include "lap_meet.h"
#include "lap_crypt.h"
#include <string.h>
#define MAGIC 0xA1              /* the 1 is the version */
#define HEAD 7
#define TAG 4
enum { R_HELLO, R_ONE, R_BYE };                 /* 0 [15] id card | 1 [slot] id card trip | 2 [slot] */
#define ASKED (1 + 4 + LAP_MEET_CARD)
#define LISTED (ASKED + 1)
#define NEW_PLACE 15
#define QUIET 3000              /* ms without the host: he is gone */
#define GONE 6000               /* ms without somebody: he has left */
#define F_HOST 0x10
#define WAY(t) ((int32_t)(now - (t)))

static int kind_size(const lap_meet_t *m, int k) { return k == R_HELLO ? ASKED : k == R_ONE ? LISTED : k == R_BYE ? 1 : m->r.size[k]; }
static void put32(uint8_t *b, uint32_t v) { for (int i = 0; i < 4; i++) b[i] = (uint8_t)(v >> 8 * i); }
static uint32_t get32(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static uint32_t raw(const lap_meet_t *m, uint32_t now) { return now + (uint32_t)m->ahead; }
/* A packet's time is old by its way here. The host sees both ways of it, a guest's clock being late by
   the one and his packet by the other, and says so in the list: half of that is ours. */
uint32_t lap_meet_clock(const lap_meet_t *m, uint32_t now) { return raw(m, now) + (m->state == LAP_MEET_HOST ? 0 : (uint32_t)(m->trip / 2)); }
int lap_meet_count(const lap_meet_t *m) { int n = 0; for (int i = 0; i < LAP_MEET_MOST; i++) n += m->who[i].here; return n; }

void lap_meet_begin(lap_meet_t *m, const lap_meet_rules *r, uint32_t id, const uint8_t card[LAP_MEET_CARD]) {
    memset(m, 0, sizeof *m);
    m->r = *r;
    /* Both sender and receiver need the kind and age bytes, and must
       fit a complete record in the per-peer history. */
    for (int k = 3; k < 16; ++k)
        if (m->r.size[k] < 2 || m->r.size[k] > sizeof m->last[0][0].rec) m->r.size[k] = 0;
    if (!m->r.every) m->r.every = 125;
    m->mine = id ? id : 1;
    m->me = m->host = -1;
    memcpy(m->link[0].at.ip, "", 1);
    memcpy(m->who[0].card, card, LAP_MEET_CARD);
}
void lap_meet_code(uint32_t random, char out[LAP_MEET_CODE + 1]) {
    for (int i = 0; i < LAP_MEET_CODE; i++, random /= 20) out[i] = LAP_MEET_LETTERS[random % 20];
    out[LAP_MEET_CODE] = 0;
}
bool lap_meet_open(lap_meet_t *m, const char *code, bool host, uint32_t now) {
    if (strlen(code) != LAP_MEET_CODE) return false;
    char say[16] = "lap_meet 1 ";
    for (int i = 0; i < LAP_MEET_CODE; i++) {
        if (!strchr(LAP_MEET_LETTERS, code[i])) return false;
        say[11 + i] = code[i];
    }
    uint8_t card[LAP_MEET_CARD], h[32];
    memcpy(card, m->who[m->me < 0 ? 0 : m->me].card, sizeof card);
    const lap_meet_rules r = m->r;
    lap_meet_begin(m, &r, m->mine, card);
    memcpy(m->code, code, LAP_MEET_CODE + 1);
    lap_sha256(say, sizeof say, m->key);
    lap_sha256(m->key, 32, h);
    m->room = (uint16_t)(h[0] | h[1] << 8);
    m->since = m->heard = now;
    m->asked = now - 10000;
    m->state = LAP_MEET_LOOKING;
    m->told = false;
    if (host) {
        m->state = LAP_MEET_HOST;
        m->me = m->host = 0;
        m->who[0].here = true;
        m->who[0].id = m->mine;
        m->timed = true;
    }
    return true;
}

/* ---- out ---- */
typedef struct { uint8_t b[LAP_MEET_PACKET]; int n; } out_t;
static void begin(lap_meet_t *m, out_t *o, uint8_t count, uint32_t now) {
    const uint32_t t = raw(m, now);
    o->b[0] = MAGIC;
    o->b[1] = (uint8_t)m->room; o->b[2] = (uint8_t)(m->room >> 8);
    o->b[3] = (uint8_t)((m->me < 0 ? NEW_PLACE : m->me) | (m->state == LAP_MEET_HOST ? F_HOST : 0));
    o->b[4] = count;
    o->b[5] = (uint8_t)t; o->b[6] = (uint8_t)(t >> 8);
    o->n = HEAD;
}
static bool add(out_t *o, const uint8_t *rec, int n) {
    if (o->n + n + TAG > LAP_MEET_PACKET) return false;
    memcpy(o->b + o->n, rec, (size_t)n);
    o->n += n;
    return true;
}
static bool finish(lap_meet_t *m, out_t *o, const lap_meet_addr *to) {
    uint8_t h[32];
    lap_hmac_sha256(m->key, 32, o->b, (size_t)o->n, h);
    memcpy(o->b + o->n, h, TAG);
    o->n += TAG;
    const bool ok = m->r.send(m->r.ctx, to, o->b, (size_t)o->n);
    if (ok) { m->bytes_out += (uint32_t)o->n; m->packets_out++; }
    return ok;
}
static void one(uint8_t *rec, int kind, int slot, uint32_t id, const uint8_t *card) {
    rec[0] = (uint8_t)(kind | slot << 4);
    put32(rec + 1, id);
    memcpy(rec + 5, card, LAP_MEET_CARD);
}
static void list(lap_meet_t *m, out_t *o) {
    uint8_t rec[LISTED];
    for (int i = 0; i < LAP_MEET_MOST; i++)
        if (m->who[i].here) { one(rec, R_ONE, i, m->who[i].id, m->who[i].card); rec[ASKED] = (uint8_t)(m->link[i].lag / 4 > 255 ? 255 : m->link[i].lag / 4); add(o, rec, LISTED); }
}
static const uint8_t *my_card(const lap_meet_t *m) { return m->who[m->me < 0 ? 0 : m->me].card; }

/* What is newer than what this one has had, with its age. */
static int news(lap_meet_t *m, out_t *o, int to, uint32_t now) {
    int n = 0;
    for (int s = 0; s < LAP_MEET_MOST; s++) {
        if (s == to || (m->state != LAP_MEET_HOST && s != m->me)) continue;
        for (int k = 3; k < 16; k++) {
            if (!m->last[s][k].n || m->seen[to][s][k] == m->last[s][k].news) continue;
            uint8_t rec[32];
            memcpy(rec, m->last[s][k].rec, m->last[s][k].n);
            const int32_t age = WAY(m->last[s][k].when) / 4;
            rec[1] = (uint8_t)(age < 0 ? 0 : age > 255 ? 255 : age);
            if (!add(o, rec, m->last[s][k].n)) return n;            /* the rest with the next one */
            m->seen[to][s][k] = m->last[s][k].news;
            n++;
        }
    }
    return n;
}
void lap_meet_say(lap_meet_t *m, int kind, const uint8_t *rec, uint32_t now) {
    if (m->me < 0 || kind < 3 || kind > 15 || !m->r.size[kind] || m->r.size[kind] > 32) return;
    if (m->r.everyone >> kind & 1 && m->state != LAP_MEET_HOST) return;
    memcpy(m->last[m->me][kind].rec, rec, m->r.size[kind]);
    m->last[m->me][kind].rec[0] = (uint8_t)(kind | m->me << 4);
    m->last[m->me][kind].n = m->r.size[kind];
    m->last[m->me][kind].when = now;
    if (!++m->last[m->me][kind].news) m->last[m->me][kind].news = 1;
}
static void forget(lap_meet_t *m, int slot) {
    memset(&m->who[slot], 0, sizeof m->who[slot]);
    memset(&m->link[slot], 0, sizeof m->link[slot]);
    memset(m->last[slot], 0, sizeof m->last[slot]);
    memset(m->seen[slot], 0, sizeof m->seen[slot]);
    for (int i = 0; i < LAP_MEET_MOST; i++) memset(m->seen[i][slot], 0, sizeof m->seen[i][slot]);
}
static void send_bye(lap_meet_t *m, int slot, const lap_meet_addr *to, uint8_t count, uint32_t now) {
    out_t o;
    const uint8_t rec = (uint8_t)(R_BYE | slot << 4);
    begin(m, &o, count, now);
    add(&o, &rec, 1);
    finish(m, &o, to);
}
void lap_meet_leave(lap_meet_t *m) {
    const uint32_t now = m->heard;
    if (m->state == LAP_MEET_IN) for (int i = 0; i < 2; i++) send_bye(m, m->me, &m->link[m->host].at, ++m->link[m->host].out, now);
    if (m->state == LAP_MEET_HOST)
        for (int i = 0; i < LAP_MEET_MOST; i++)
            if (i != m->me && m->who[i].here) send_bye(m, m->me, &m->link[i].at, ++m->link[i].out, now);
    m->state = LAP_MEET_OFF;
}
void lap_meet_put_out(lap_meet_t *m, int slot) {
    if (m->state != LAP_MEET_HOST || slot < 0 || slot >= LAP_MEET_MOST || slot == m->me || !m->who[slot].here) return;
    m->put_out[m->nput++ & 3] = m->who[slot].id;
    send_bye(m, slot, &m->link[slot].at, ++m->link[slot].out, m->heard);
    forget(m, slot);
    m->told = false;
}
static void take_over(lap_meet_t *m, uint32_t now) {
    if (m->host >= 0 && m->host != m->me) forget(m, m->host);
    m->state = LAP_MEET_HOST;
    m->host = m->me;
    m->told = false;
    m->listed = now - 10000;
    for (int i = 0; i < LAP_MEET_MOST; i++) {
        m->link[i].heard = now;             /* they have a while to come back */
        m->link[i].at.port = 0;
        memset(m->seen[i], 0, sizeof m->seen[i]);
    }
}
static void look_again(lap_meet_t *m, uint32_t now) { m->state = LAP_MEET_AGAIN; m->since = now; m->asked = now - 10000; }

void lap_meet_update(lap_meet_t *m, uint32_t now) {
    out_t o;
    if (m->state == LAP_MEET_LOOKING || m->state == LAP_MEET_AGAIN) {
        const bool again = m->state == LAP_MEET_AGAIN;
        if (WAY(m->asked) >= 500) {
            uint8_t rec[LISTED];
            m->asked = now;
            begin(m, &o, 0, now);
            one(rec, R_HELLO, NEW_PLACE, m->mine, my_card(m));
            add(&o, rec, ASKED);
            finish(m, &o, NULL);
        }
        if (!again) { if (WAY(m->since) > 6000) m->state = m->told ? LAP_MEET_FULL : LAP_MEET_NOBODY; return; }
        int before = 0;                     /* who stands before me in the line */
        for (int i = 0; i < m->me; i++) before += i != m->host && m->who[i].here;
        if (WAY(m->since) >= before * 2500) take_over(m, now);
        return;
    }
    if (m->state == LAP_MEET_IN) {
        if (WAY(m->heard) > QUIET) { look_again(m, now); return; }
        const int h = m->host;
        if (WAY(m->link[h].sent) < (int32_t)m->r.every) return;
        begin(m, &o, (uint8_t)(m->link[h].out + 1), now);
        if (!news(m, &o, h, now) && WAY(m->link[h].sent) < 1000) return;
        if (finish(m, &o, &m->link[h].at)) m->link[h].out++;
        m->link[h].sent = now;
        return;
    }
    if (m->state != LAP_MEET_HOST) return;
    for (int i = 0; i < LAP_MEET_MOST; i++)
        if (i != m->me && m->who[i].here && WAY(m->link[i].heard) > GONE) { forget(m, i); m->told = false; }
    if (!m->told) { m->told = true; for (int i = 0; i < LAP_MEET_MOST; i++) m->link[i].listed = now - 10000; }
    if (WAY(m->listed) >= 1000) {           /* a host says who is here, so that lost ones and a second host hear it */
        m->listed = now;
        begin(m, &o, 0, now);
        list(m, &o);
        finish(m, &o, NULL);
    }
    int sent = 0;                           /* three a frame: a socket holds four */
    for (int j = 0; j < LAP_MEET_MOST && sent < 3; j++) {
        const int i = (m->from + j) % LAP_MEET_MOST;
        if (i == m->me || !m->who[i].here || !m->link[i].at.port) continue;
        const bool names = WAY(m->link[i].listed) >= 1000;
        if (WAY(m->link[i].sent) < (int32_t)m->r.every) continue;
        begin(m, &o, (uint8_t)(m->link[i].out + 1), now);
        if (names) { list(m, &o); m->link[i].listed = now; }
        if (!news(m, &o, i, now) && !names) continue;
        if (finish(m, &o, &m->link[i].at)) m->link[i].out++;
        m->link[i].sent = now;
        sent++;
        m->from = i + 1;
    }
}

/* ---- in ---- */
static void clock_in(lap_meet_t *m, uint16_t t, uint32_t now) {
    /* The packet that was quickest is nearest the truth: up at once, down slowly. */
    const int16_t diff = (int16_t)(uint16_t)(t - (uint16_t)raw(m, now));
    if (!m->timed) { m->ahead += diff; m->timed = true; }
    else if (diff > 1000 || diff < -1500) m->ahead += diff;
    else if (diff > 0) m->ahead += diff > 20 ? 20 : diff;
    else if (diff < -60) m->ahead -= 1;
}
/* Every record known, whole, in its range and from one who may say it. */
static bool whole(const lap_meet_t *m, const uint8_t *b, int n, int from, bool host) {
    int k = 0;
    for (int at = HEAD; at < n; at += k) {
        const int kind = b[at] & 15, slot = b[at] >> 4;
        k = kind_size(m, kind);
        if (!k || at + k > n) return false;
        if (kind == R_HELLO) { if (host || slot != NEW_PLACE || n != HEAD + ASKED || !get32(b + at + 1)) return false; continue; }
        if (from == NEW_PLACE || slot >= LAP_MEET_MOST) return false;
        if (kind == R_ONE) { if (!host || !get32(b + at + 1)) return false; continue; }
        if (!host && slot != from) return false;
        if (kind == R_BYE) continue;
        if (m->r.everyone >> kind & 1 && (!host || slot != from)) return false;
        if (m->r.check && !m->r.check(m->r.ctx, kind, b + at)) return false;
    }
    return true;
}
static void take(lap_meet_t *m, const uint8_t *rec, uint32_t t) {       /* t: our own clock when the packet left */
    const int kind = rec[0] & 15, slot = rec[0] >> 4, n = m->r.size[kind];
    const uint32_t when = t - rec[1] * 4u;
    if (m->last[slot][kind].n && (int32_t)(when - m->last[slot][kind].when) < -5000) return;
    memcpy(m->last[slot][kind].rec, rec, (size_t)n);
    m->last[slot][kind].n = (uint8_t)n;
    m->last[slot][kind].when = when;
    if (!++m->last[slot][kind].news) m->last[slot][kind].news = 1;
    if (m->r.got) m->r.got(m->r.ctx, slot, kind, rec, when + (uint32_t)m->ahead);
}
static void hello(lap_meet_t *m, const lap_meet_addr *from, const uint8_t *rec, uint32_t now) {
    const uint32_t id = get32(rec + 1);
    if (id == m->mine) return;
    int slot = -1;
    for (int i = 0; i < 4; i++) if (m->put_out[i] == id) { send_bye(m, NEW_PLACE & 7, from, 0, now); return; }
    for (int i = 0; i < LAP_MEET_MOST; i++) if (m->who[i].here && m->who[i].id == id) slot = i;
    for (int i = 0; i < LAP_MEET_MOST && slot < 0; i++) if (!m->who[i].here) slot = i;
    if (slot >= 0) {
        if (!m->who[slot].here) forget(m, slot);
        m->who[slot].here = true;
        m->who[slot].id = id;
        memcpy(m->who[slot].card, rec + 5, LAP_MEET_CARD);
        m->link[slot].at = *from;
        m->link[slot].heard = now;
        m->link[slot].any = false;
        m->link[slot].lag = -1;
        memset(m->seen[slot], 0, sizeof m->seen[slot]);
        m->told = false;
        return;
    }
    out_t o;                                /* full: he sees who is here and that he is not */
    begin(m, &o, 0, now);
    list(m, &o);
    finish(m, &o, from);
}
void lap_meet_heard(lap_meet_t *m, const lap_meet_addr *at, const void *data, size_t len, uint32_t now) {
    const uint8_t *b = data;
    uint8_t h[32];
    if (m->state == LAP_MEET_OFF || m->state >= LAP_MEET_NOBODY) return;
    m->bytes_in += (uint32_t)len;
    if (len < HEAD + 1 + TAG || len > LAP_MEET_PACKET || b[0] != MAGIC || (b[1] | b[2] << 8) != m->room) { m->dropped++; return; }
    const int n = (int)len - TAG, from = b[3] & 15;
    const bool host = b[3] & F_HOST;
    lap_hmac_sha256(m->key, 32, b, (size_t)n, h);
    if (!lap_same(h, b + n, TAG) || (b[3] & 0xE0) || (from >= LAP_MEET_MOST && (host || from != NEW_PLACE)) || !whole(m, b, n, from, host)) { m->dropped++; return; }
    const bool open = (b[HEAD] & 15) == R_HELLO, names = (b[HEAD] & 15) == R_ONE;
    if (open) { if (m->state == LAP_MEET_HOST) hello(m, at, b + HEAD, now); return; }
    if (m->state == LAP_MEET_HOST) {
        if (host) {                         /* two hosts under one code: the larger group stays, then the lower number */
            int count = 0;
            uint32_t his = 0;
            for (int i = HEAD; i + LISTED <= n && (b[i] & 15) == R_ONE; i += LISTED) { count++; if (b[i] >> 4 == from) his = get32(b + i + 1); }
            const int mine = lap_meet_count(m);
            if (!names || !his || his == m->mine || count < mine || (count == mine && his > m->mine)) return;
            m->host = -1;
            look_again(m, now + 4000);      /* he is there already: ask him, do not take over */
            return;
        }
        if (from < LAP_MEET_MOST && from != m->me && m->who[from].here && !m->link[from].at.port) {    /* one of the last host's */
            m->link[from].at = *at;
            m->link[from].lag = -1;
        }
        if (from == m->me || from >= LAP_MEET_MOST || !m->who[from].here || strcmp(at->ip, m->link[from].at.ip) || at->port != m->link[from].at.port) { m->dropped++; return; }
        if (m->link[from].any && (int8_t)(b[4] - m->link[from].in) <= 0 && WAY(m->link[from].heard) < 1500) { m->dropped++; return; }
        m->link[from].in = b[4];
        m->link[from].any = true;
        m->link[from].heard = m->heard = now;
        int late = (int16_t)(uint16_t)((uint16_t)raw(m, now) - (uint16_t)(b[5] | b[6] << 8));
        if (late < 0) late = 0;
        if (m->link[from].lag < 0 || late < m->link[from].lag) m->link[from].lag = late; else m->link[from].lag += late > m->link[from].lag;
        const uint32_t t = now - (uint32_t)late + (uint32_t)(m->link[from].lag / 2);
        for (int i = HEAD; i < n; i += kind_size(m, b[i] & 15)) {
            if ((b[i] & 15) == R_BYE) { forget(m, from); m->told = false; return; }
            take(m, b + i, t);
        }
        return;
    }
    if (!host) { m->dropped++; return; }
    int me = -1, count = 0;
    if (names) {
        for (int i = HEAD; i + LISTED <= n && (b[i] & 15) == R_ONE; i += LISTED) { count++; if (get32(b + i + 1) == m->mine) me = b[i] >> 4; }
    }
    if (m->state != LAP_MEET_IN) {
        if ((b[HEAD] & 15) == R_BYE && b[4] == 0) { m->state = LAP_MEET_PUT_OUT; return; }
        if (!names) return;
        if (me < 0) { if (count == LAP_MEET_MOST) m->told = true; return; }     /* told: seen a full house */
        uint8_t card[LAP_MEET_CARD];
        memcpy(card, my_card(m), sizeof card);
        if (m->me != me) forget(m, me);
        if (m->host >= 0 && m->host != from) forget(m, m->host);
        m->me = me;
        m->host = from;
        memcpy(m->who[me].card, card, sizeof card);
        m->state = LAP_MEET_IN;
        m->timed = m->told = m->named = false;
        m->trip = 0;
        memset(&m->link[from], 0, sizeof m->link[from]);
        memset(m->seen[from], 0, sizeof m->seen[from]);
        m->link[from].at = *at;
        m->link[from].sent = now - 10000;
    } else if (from != m->host || strcmp(at->ip, m->link[from].at.ip) || at->port != m->link[from].at.port) { m->dropped++; return; }
    else if (b[4] && m->link[from].any && (int8_t)(b[4] - m->link[from].in) <= 0 && WAY(m->heard) < 1500) { m->dropped++; return; }
    if (b[4]) { m->link[from].in = b[4]; m->link[from].any = true; }
    m->heard = now;
    clock_in(m, (uint16_t)(b[5] | b[6] << 8), now);
    const uint16_t sent = (uint16_t)(b[5] | b[6] << 8);
    if (names && (!m->named || (int16_t)(uint16_t)(sent - m->names) > 0)) {
        m->names = sent;
        m->named = true;
        bool here[LAP_MEET_MOST] = {false};
        for (int i = HEAD; i + LISTED <= n && (b[i] & 15) == R_ONE; i += LISTED) {
            const int s = b[i] >> 4;
            const uint32_t id = get32(b + i + 1);
            here[s] = true;
            if (m->who[s].here && m->who[s].id != id) forget(m, s);
            m->who[s].here = true;
            m->who[s].id = id;
            if (s != m->me) memcpy(m->who[s].card, b + i + 5, LAP_MEET_CARD);
            else m->trip += (b[i + ASKED] * 4 - m->trip) * (m->trip > 0 ? .3f : 1);
        }
        for (int s = 0; s < LAP_MEET_MOST; s++)
            if (m->who[s].here && !here[s]) {
                /* he took us for gone, or put us out: asking again brings one or the other */
                if (s == m->me) { look_again(m, now + 4000); return; }
                forget(m, s);
            }
    }
    const uint32_t t = now - (uint32_t)(int32_t)(int16_t)(uint16_t)((uint16_t)raw(m, now) - (uint16_t)(b[5] | b[6] << 8));
    for (int i = HEAD; i < n; i += kind_size(m, b[i] & 15)) {
        const int kind = b[i] & 15, slot = b[i] >> 4;
        if (kind == R_BYE) {
            if (slot == m->me) { m->state = LAP_MEET_PUT_OUT; return; }
            if (slot == m->host) { look_again(m, now); return; }
        } else if (kind != R_ONE && slot != m->me && m->who[slot].here) take(m, b + i, t);
    }
}
