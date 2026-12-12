#include "ls_uls.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define TOP 8
#define CHUNK 32
#define REC 12u
#define SITE 16u
#define LIC 20u

typedef struct {
    FILE *f;
    uint32_t n_rec, n_site, n_lic, n_str, off_page, n_page, off_rec, off_site, off_lic, off_str;
    uint8_t shift;
} pack_t;

typedef struct {
    float score;
    uint32_t site, hz;
    uint8_t mode, cls;
} cand_t;

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int16_t le16(const uint8_t *p) { return (int16_t)(uint16_t)(p[0] | p[1] << 8); }

static bool at(FILE *f, uint32_t off, void *buf, size_t n)
{
    return !fseek(f, (long)off, SEEK_SET) && fread(buf, 1, n, f) == n;
}

static bool open_pack(pack_t *p, const char *path)
{
    uint8_t h[64];
    uint32_t v[10];
    p->f = fopen(path, "rb");
    if (!p->f) return false;
    if (fread(h, 1, sizeof h, p->f) != sizeof h || memcmp(h, "LSUL", 4) || h[4] != 1 || h[5] < 4 || h[5] > 12 ||
        h[6] != 64 || h[7]) goto bad;
    for (int i = 0; i < 10; i++) v[i] = le32(h + 12 + 4*i);
    p->n_rec = v[0]; p->n_site = v[1]; p->n_lic = v[2]; p->n_str = v[3]; p->off_page = v[4]; p->n_page = v[5];
    p->off_rec = v[6]; p->off_site = v[7]; p->off_lic = v[8]; p->off_str = v[9]; p->shift = h[5];
    if (fseek(p->f, 0, SEEK_END)) goto bad;
    const long size = ftell(p->f);
    if (size < 64 || p->off_page < 64 || !p->n_str ||
        p->n_page != (uint32_t)(((uint64_t)p->n_rec + (1u << p->shift) - 1) >> p->shift) ||
        (uint64_t)p->off_page + 4ull*p->n_page > p->off_rec ||
        (uint64_t)p->off_rec + (uint64_t)REC*p->n_rec > p->off_site ||
        (uint64_t)p->off_site + (uint64_t)SITE*p->n_site > p->off_lic ||
        (uint64_t)p->off_lic + (uint64_t)LIC*p->n_lic > p->off_str ||
        (uint64_t)p->off_str + p->n_str > (uint64_t)size) goto bad;
    return true;
bad:
    fclose(p->f);
    p->f = NULL;
    return false;
}

static uint32_t first_page(const pack_t *p, uint32_t lo)
{
    uint32_t a = 0, b = p->n_page;
    uint8_t q[4];
    while (b - a > 1) {
        const uint32_t m = a + (b - a)/2;
        if (!at(p->f, p->off_page + 4*m, q, 4)) return 0;
        if (le32(q) < lo) a = m;
        else b = m;
    }
    return a;
}

static void str_at(const pack_t *p, uint32_t off, char *out, size_t cap)
{
    out[0] = 0;
    if (off >= p->n_str) return;
    const size_t n = p->n_str - off < cap - 1 ? p->n_str - off : cap - 1;
    if (at(p->f, p->off_str + off, out, n)) out[n] = 0;
    else out[0] = 0;
}

static float km_from(float lat, float lon, float kx, float b_lat, float b_lon)
{
    float dl = b_lon - lon;
    if (dl > 180) dl -= 360;
    if (dl < -180) dl += 360;
    const float dx = dl*kx, dy = (b_lat - lat)*110.57f;
    return sqrtf(dx*dx + dy*dy);
}

const char *ls_uls_mode_name(unsigned mode)
{
    static const char *const M[] = { "", "NFM", "P25", "P25P2", "DMR", "NXDN", "DATA", "AM", "FM", "DIG", "PAGER" };
    return mode < sizeof M/sizeof *M ? M[mode] : "";
}

void ls_uls_words(const ls_uls_hit_t *h, char *who, unsigned who_cap, char *note, unsigned note_cap)
{
    if (h->individual) {
        snprintf(who, who_cap, "individual licence");
        snprintf(note, note_cap, "service %s", h->svc);
    } else {
        snprintf(who, who_cap, "%s", h->name[0] ? h->name : h->call);
        snprintf(note, note_cap, "%s", h->call);
    }
}

int ls_uls_find(const char *path, uint64_t hz, uint32_t tol_hz, double lat, double lon, float max_km,
                ls_uls_hit_t *out, int cap)
{
    pack_t p;
    if (!path || !out || cap <= 0 || !hz || hz > UINT32_MAX || !open_pack(&p, path)) return 0;
    const uint32_t lo = hz > tol_hz ? (uint32_t)(hz - tol_hz) : 0;
    const uint32_t hi = hz + tol_hz > UINT32_MAX ? UINT32_MAX : (uint32_t)(hz + tol_hz);
    const float la = (float)lat, lo_deg = (float)lon, kx = 111.32f*cosf(la*0.017453293f);
    cand_t top[TOP];
    int nt = 0;
    unsigned seen = 0;
    uint8_t buf[CHUNK*REC];
    bool done = false;
    for (uint32_t i = first_page(&p, lo) << p.shift; !done && i < p.n_rec;) {
        const uint32_t n = p.n_rec - i < CHUNK ? p.n_rec - i : CHUNK;
        if (!at(p.f, p.off_rec + REC*i, buf, REC*n)) break;
        for (uint32_t j = 0; j < n; j++) {
            const uint8_t *r = buf + REC*j;
            const uint32_t f = le32(r), meta = le32(r + 8);
            if (f < lo) continue;
            if (f > hi) { done = true; break; }
            const float km = km_from(la, lo_deg, kx, le16(r + 4)*0.01f, le16(r + 6)*0.01f);
            if (!(km <= max_km) || (meta & 0xFFFFFu) >= p.n_site) continue;
            seen++;
            const cand_t c = { km + (float)(f > hz ? f - hz : hz - f)/100.0f, meta & 0xFFFFFu, f,
                               (uint8_t)(meta >> 20 & 15), (uint8_t)(meta >> 24 & 3) };
            int k = nt < TOP ? nt++ : TOP;
            while (k > 0 && top[k - 1].score > c.score) {
                if (k < TOP) top[k] = top[k - 1];
                k--;
            }
            if (k < TOP) top[k] = c;
        }
        i += n;
    }
    int got = 0;
    uint32_t used[TOP];
    for (int k = 0; k < nt && got < cap; k++) {
        uint8_t s[SITE], l[LIC];
        if (!at(p.f, p.off_site + SITE*top[k].site, s, SITE)) continue;
        const uint32_t li = le32(s + 8) & 0xFFFFFu;
        bool dup = false;
        for (int j = 0; j < got; j++) dup = dup || used[j] == li;
        if (dup || li >= p.n_lic || !at(p.f, p.off_lic + LIC*li, l, LIC)) continue;
        used[got] = li;
        ls_uls_hit_t *h = &out[got++];
        memset(h, 0, sizeof *h);
        h->hz = top[k].hz;
        h->km = km_from(la, lo_deg, kx, (float)(int32_t)le32(s)*1e-5f, (float)(int32_t)le32(s + 4)*1e-5f);
        h->others = (uint16_t)(seen > 65536 ? 65535 : seen - 1);
        h->mode = top[k].mode;
        h->cls = top[k].cls;
        h->radius_km = (uint8_t)(le32(s + 8) >> 20);
        h->individual = l[12] & 1;
        memcpy(h->call, l, 10);
        h->svc[0] = (char)l[10];
        h->svc[1] = (char)l[11];
        str_at(&p, le32(l + 14), h->name, sizeof h->name);
        str_at(&p, le32(s + 12), h->city, sizeof h->city);
    }
    fclose(p.f);
    return got;
}
