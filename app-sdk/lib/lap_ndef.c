#include "lap_ndef.h"
#include <stdio.h>
#include <string.h>

static const char *const PRE[] = {"", "http://www.", "https://www.", "http://", "https://", "tel:", "mailto:", "ftp://anonymous:anonymous@", "ftp://ftp.",
    "ftps://", "sftp://", "smb://", "nfs://", "ftp://", "dav://", "news:", "telnet://", "imap:", "rtsp://", "urn:", "pop:", "sip:", "sips:", "tftp:",
    "btspp://", "btl2cap://", "btgoep://", "tcpobex://", "irdaobex://", "file://", "urn:epc:id:", "urn:epc:tag:", "urn:epc:pat:", "urn:epc:raw:",
    "urn:epc:", "urn:nfc:"};
#define PRES (sizeof(PRE) / sizeof(PRE[0]))
enum { WSC_CRED = 0x100E, WSC_SSID = 0x1045, WSC_KEY = 0x1027 };

static void words(char *out, size_t cap, const char *head, const uint8_t *d, size_t n) {
    size_t k = (size_t)snprintf(out, cap, "%s", head);
    if (k >= cap) k = cap - 1;
    for (size_t i = 0; i < n && k + 1 < cap; i++) out[k++] = d[i] == '\n' || d[i] == '\r' || d[i] == '\t' ? ' ' : d[i] < 32 || d[i] > 126 ? '.' : (char)d[i];
    out[k] = 0;
}
static bool is(const uint8_t *t, size_t n, const char *s) { return n == strlen(s) && !memcmp(t, s, n); }
static void link_kind(lap_ndef_rec_t *r) {
    static const struct { const char *p; uint8_t k; } K[] = {{"tel:", LAP_NDEF_PHONE}, {"sms:", LAP_NDEF_PHONE}, {"mailto:", LAP_NDEF_MAIL}, {"geo:", LAP_NDEF_PLACE}};
    r->kind = LAP_NDEF_LINK;
    for (int i = 0; i < 4; i++) if (!strncmp(r->text, K[i].p, strlen(K[i].p))) r->kind = K[i].k;
}
static void uri(lap_ndef_rec_t *r, const uint8_t *p, size_t n) {
    if (n) words(r->text, sizeof(r->text), p[0] < PRES ? PRE[p[0]] : "", p + 1, n - 1);
    link_kind(r);
}
static void wsc(lap_ndef_rec_t *r, const uint8_t *p, size_t n) {
    for (size_t i = 0; i + 4 <= n;) {
        const unsigned t = (unsigned)p[i] << 8 | p[i + 1], l = (unsigned)p[i + 2] << 8 | p[i + 3];
        i += 4;
        if (l > n - i) return;
        if (t == WSC_CRED) { if (r->text[0]) return; continue; }     /* step into it; of several networks the first one counts */
        if (t == WSC_SSID) words(r->text, sizeof(r->text), "", p + i, l);
        if (t == WSC_KEY) words(r->more, sizeof(r->more), "", p + i, l);
        i += l;
    }
}
/* one line of a contact: "FN:Ann" or "TEL;TYPE=cell:..." */
static bool line(const uint8_t *p, size_t n, const char *key, const uint8_t **v, size_t *len) {
    const size_t k = strlen(key);
    for (size_t i = 0; i < n;) {
        size_t e = i;
        while (e < n && p[e] != '\n' && p[e] != '\r') e++;
        if (e - i > k && !memcmp(p + i, key, k) && (p[i + k] == ':' || p[i + k] == ';')) {
            size_t c = i + k;
            while (c < e && p[c] != ':') c++;
            if (c < e) { *v = p + c + 1; *len = e - c - 1; return *len > 0; }
        }
        i = e + 1;
    }
    return false;
}
static void contact(lap_ndef_rec_t *r, const uint8_t *p, size_t n) {
    const uint8_t *v;
    size_t l;
    r->kind = LAP_NDEF_CONTACT;
    if (line(p, n, "FN", &v, &l) || line(p, n, "N", &v, &l)) words(r->text, sizeof(r->text), "", v, l);
    if (line(p, n, "TEL", &v, &l)) words(r->more, sizeof(r->more), "", v, l);
    if (line(p, n, "EMAIL", &v, &l)) {
        char head[64];
        snprintf(head, sizeof(head), "%.60s%s", r->more, r->more[0] ? "  " : "");
        words(r->more, sizeof(r->more), head, v, l);
    }
}
static int take(lap_ndef_t *m, const uint8_t *d, size_t n, size_t base, bool inner);
static void one(lap_ndef_t *m, lap_ndef_rec_t *r, int tnf, const uint8_t *t, size_t tl, const uint8_t *p, size_t n, size_t at) {
    r->kind = LAP_NDEF_OTHER;
    if (tnf == 0) { r->kind = LAP_NDEF_NONE; snprintf(r->text, sizeof(r->text), "empty"); }
    else if (tnf == 1 && is(t, tl, "T") && n) {
        const size_t lang = p[0] & 63;
        r->kind = LAP_NDEF_TEXT;
        if (p[0] & 128) {                   /* UTF-16, the Latin part of it */
            size_t k = 0;
            for (size_t i = 1 + lang; i + 1 < n && k + 1 < sizeof(r->text); i += 2) if (p[i] < 0xfe) r->text[k++] = p[i] || p[i + 1] < 32 || p[i + 1] > 126 ? '.' : (char)p[i + 1];
            r->text[k] = 0;
        } else if (1 + lang <= n) words(r->text, sizeof(r->text), "", p + 1 + lang, n - 1 - lang);
    } else if (tnf == 1 && is(t, tl, "U")) uri(r, p, n);
    else if (tnf == 1 && is(t, tl, "Sp")) {     /* a poster: a link with a title in it */
        static lap_ndef_t in;
        memset(&in, 0, sizeof(in));
        take(&in, p, n, at, true);
        r->kind = LAP_NDEF_LINK;
        for (int i = 0; i < in.n; i++) {
            if (in.r[i].kind == LAP_NDEF_TEXT) snprintf(r->more, sizeof(r->more), "%.95s", in.r[i].text);
            else if (in.r[i].kind != LAP_NDEF_OTHER && !r->text[0]) { snprintf(r->text, sizeof(r->text), "%s", in.r[i].text); r->kind = in.r[i].kind; }
        }
    } else if (tnf == 3) { words(r->text, sizeof(r->text), "", t, tl); link_kind(r); }
    else if (tnf == 2 && is(t, tl, "application/vnd.wfa.wsc")) { r->kind = LAP_NDEF_WIFI; wsc(r, p, n); }
    else if (tnf == 2 && (is(t, tl, "text/vcard") || is(t, tl, "text/x-vcard") || is(t, tl, "text/x-vCard"))) contact(r, p, n);
    else if (tnf == 2 && is(t, tl, "text/plain")) { r->kind = LAP_NDEF_TEXT; words(r->text, sizeof(r->text), "", p, n); }
    else if (tnf == 2 && is(t, tl, "application/vnd.bluetooth.ep.oob") && n >= 8) {
        r->kind = LAP_NDEF_BLUETOOTH;
        snprintf(r->more, sizeof(r->more), "%02x:%02x:%02x:%02x:%02x:%02x", p[7], p[6], p[5], p[4], p[3], p[2]);
        for (size_t i = 8; i + 1 < n && p[i]; i += 1u + p[i]) if ((p[i + 1] == 8 || p[i + 1] == 9) && i + 1 + p[i] <= n) words(r->text, sizeof(r->text), "", p + i + 2, p[i] - 1u);
        if (!r->text[0]) snprintf(r->text, sizeof(r->text), "a Bluetooth device");
    } else if (tnf == 4 && is(t, tl, "android.com:pkg")) { r->kind = LAP_NDEF_APP; words(r->text, sizeof(r->text), "", p, n); }
    else { words(r->text, sizeof(r->text), "", t, tl); snprintf(r->more, sizeof(r->more), "%u bytes of its own kind", (unsigned)n); }
    (void)m;
}
static int take(lap_ndef_t *m, const uint8_t *d, size_t n, size_t base, bool inner) {
    for (size_t i = 0; i < n && m->n < 6;) {
        const uint8_t f = d[i];
        const size_t at = i;
        size_t len, il = 0;
        if (f & 0x20 || i + ((f & 0x10) ? 3u : 6u) > n) { m->bad = 1; break; }     /* pieces of a record: nobody writes them on a tag */
        const size_t tl = d[i + 1];
        i += 2;
        if (f & 0x10) len = d[i++]; else { len = (size_t)d[i] << 24 | (size_t)d[i + 1] << 16 | (size_t)d[i + 2] << 8 | d[i + 3]; i += 4; }
        if (f & 0x08) { if (i >= n) { m->bad = 1; break; } il = d[i++]; }
        if (len > n || tl + il + len > n - i) { m->bad = 1; break; }
        lap_ndef_rec_t *r = &m->r[m->n++];
        const uint8_t *t = d + i, *p = d + i + tl + il;
        r->at = (uint16_t)(base + at); r->head = (uint16_t)(i + tl + il - at); r->len = (uint16_t)len;
        if (inner && tl == 2 && !memcmp(t, "Sp", 2)) r->kind = LAP_NDEF_OTHER; else one(m, r, f & 7, t, tl, p, len, base + at);
        i += tl + il + len;
        if (f & 0x40) break;
    }
    return m->n;
}
int lap_ndef_read(lap_ndef_t *m, const uint8_t *d, size_t n) { memset(m, 0, sizeof(*m)); return take(m, d, n, 0, false); }
const char *lap_ndef_kind(int k) {
    static const char *const N[] = {"EMPTY", "TEXT", "LINK", "WI-FI", "CONTACT", "PHONE", "MAIL", "PLACE", "APP", "BLUETOOTH", "SOMETHING ELSE"};
    return N[k >= 0 && k <= LAP_NDEF_OTHER ? k : LAP_NDEF_OTHER];
}
static int put(uint8_t *out, size_t cap, uint8_t tnf, const char *type, const uint8_t *a, size_t an, const char *b) {
    const size_t tl = strlen(type), bn = strlen(b), n = an + bn;
    if (n > 255 || 3 + tl + n > cap) return 0;
    out[0] = 0xD0 | tnf; out[1] = (uint8_t)tl; out[2] = (uint8_t)n;
    memcpy(out + 3, type, tl); memcpy(out + 3 + tl, a, an); memcpy(out + 3 + tl + an, b, bn);
    return (int)(3 + tl + n);
}
int lap_ndef_text(uint8_t *out, size_t cap, const char *text) { return put(out, cap, 1, "T", (const uint8_t *)"\002en", 3, text); }
int lap_ndef_link(uint8_t *out, size_t cap, const char *url) {
    uint8_t best = 0;
    for (uint8_t i = 1; i < PRES; i++) if (strlen(PRE[i]) > strlen(PRE[best]) && !strncmp(url, PRE[i], strlen(PRE[i]))) best = i;
    return put(out, cap, 1, "U", &best, 1, url + strlen(PRE[best]));
}
int lap_ndef_wifi(uint8_t *out, size_t cap, const char *ssid, const char *pw) {
    uint8_t c[128];
    const size_t s = strlen(ssid), p = strlen(pw);
    size_t k = 0;
    if (!s || s > 32 || p > 63) return 0;
#define A(t, l) do { c[k++] = (uint8_t)((t) >> 8); c[k++] = (uint8_t)(t); c[k++] = 0; c[k++] = (uint8_t)(l); } while (0)
    A(WSC_CRED, 4 + 1 + 4 + s + 6 + 6 + 4 + p);
    A(0x1026, 1); c[k++] = 1;                                   /* network index */
    A(WSC_SSID, s); memcpy(c + k, ssid, s); k += s;
    A(0x1003, 2); c[k++] = 0; c[k++] = p ? 0x20 : 1;            /* WPA2 personal, or open */
    A(0x100F, 2); c[k++] = 0; c[k++] = p ? 8 : 1;               /* AES, or none */
    A(WSC_KEY, p); memcpy(c + k, pw, p); k += p;
#undef A
    return put(out, cap, 2, "application/vnd.wfa.wsc", c, k, "");
}
const char *lap_ndef_card(uint16_t atqa, uint8_t sak, int cap) {
    if (sak & 0x20) return atqa == 0x0344 || atqa == 0x4403 ? "MIFARE DESFire" : "chip card, passport or phone";
    switch (sak) {
    case 0x00: return cap == 144 ? "NTAG213" : cap == 496 ? "NTAG215" : cap == 872 ? "NTAG216" : cap == 48 ? "MIFARE Ultralight" : "NFC tag, type 2";
    case 0x08: case 0x88: return "MIFARE Classic 1K";
    case 0x18: return "MIFARE Classic 4K";
    case 0x09: return "MIFARE Mini";
    case 0x10: case 0x11: return "MIFARE Plus";
    default: return "unknown card";
    }
}
