/* See rt_feed.h. */
#include "rt_feed.h"

#include <stdio.h>
#include <string.h>

#include "../ls_ble_ad.h"
#include "../ls_sigs.h"
#include "../ls_sweep_app.h"

#define PASS_MS 2000
#define LOG_MS  20000

static rt_dev_t *dev_of(rt_feed_t *f, uint8_t src, const uint8_t mac[6], int64_t ms)
{
    rt_dev_t *old = &f->dev[0];
    for (int i = 0; i < RT_DEVS; i++) {
        rt_dev_t *d = &f->dev[i];
        if (d->src == src && !memcmp(d->mac, mac, 6)) return d;
        if (old->src && (!d->src || d->ms < old->ms)) old = d;
    }
    memset(old, 0, sizeof(*old));
    old->src = src;
    old->ms = ms - PASS_MS;
    memcpy(old->mac, mac, 6);
    return old;
}

/* Text for one line of a screen and of the log. */
static void clean(char *out, size_t cap, const uint8_t *s, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap; i++)
        if (s[i] > 32 && s[i] != 127 && s[i] != '"') out[k++] = (char)s[i];
        else if (s[i] <= 32 && k && out[k - 1] != ' ') out[k++] = ' ';
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
}

uint8_t rt_feed_cats(bool wifi, const uint8_t mac[6], uint8_t type, const char *name, const uint8_t *ad, size_t len)
{
    ls_sweep_match_t m;
    uint8_t cats = 0;
    bool hit;
    if (wifi) hit = ls_sweep_parse_wifi(mac, name, &m);
    else {
        uint8_t air[6];
        for (int i = 0; i < 6; i++) air[i] = mac[5 - i];
        hit = ls_sweep_parse_ble_from(air, type, ad, len, &m);
    }
    if (hit) switch (m.category) {
    case SW_CAMERA: cats |= RT_CAT_CAMERA; break;
    case SW_BODYCAM: cats |= RT_CAT_BODYCAM; break;
    case SW_DRONE: cats |= RT_CAT_DRONE; break;
    /* A tag beside its owner's phone is somebody's keys, not a tail. */
    case SW_TRACKER: if (m.state != SW_STATE_NEAR) cats |= RT_CAT_TRACKER; break;
    default: break;
    }
    /* The finer words come from the table's tags. */
    wd_obs_t o;
    memset(&o, 0, sizeof(o));
    o.kind = wifi ? WD_WIFI : WD_BLE;
    memcpy(o.addr, mac, 6);
    snprintf(o.name, sizeof(o.name), "%.32s", name);
    const wd_sig_ble_t b = { .mfg0 = -1, .svc0 = -1, .no_oui = wifi ? (mac[0] & 2) != 0 : (type & 1) != 0 };
    uint16_t tags = 0;
    const uint16_t at = wd_sig_match_ble(&o, &b, &tags);
    const wd_sig_info_t *s = at ? wd_sig_at(at - 1) : NULL;
    if (s && s->alert) {
        if (tags & WD_T_ALPR) cats |= RT_CAT_FLOCK | RT_CAT_CAMERA;
        if (tags & WD_T_POLICE) cats |= RT_CAT_POLICE;
        if (tags & WD_T_BODYCAM) cats |= RT_CAT_BODYCAM;
    }
    if (hit && rt_has(m.label, "flock")) cats |= RT_CAT_FLOCK | RT_CAT_CAMERA;
    if ((hit && rt_has(m.label, "axon")) || (s && s->alert && rt_has(s->label, "axon"))) cats |= RT_CAT_AXON | RT_CAT_BODYCAM;
    return cats;
}

bool rt_feed_advert(rt_feed_t *f, int64_t ms, const uint8_t addr[6], uint8_t type, int rssi,
                    const uint8_t *data, size_t len, rt_event_t *ev)
{
    uint8_t mac[6];
    size_t nl = 0;
    for (int i = 0; i < 6; i++) mac[i] = addr[5 - i];
    const uint8_t *nm = ls_ble_ad_name(data, len, &nl);
    rt_dev_t *d = dev_of(f, RT_EV_BLE + 1, mac, ms);
    const bool named = nm && nl && !d->name[0];
    if (ms - d->ms < PASS_MS && !named) return false;
    if (named) clean(d->name, sizeof(d->name), nm, nl);
    d->cats |= rt_feed_cats(false, mac, type, d->name, data, len);
    d->ms = ms;
    d->rssi = (int8_t)(rssi < -127 ? -127 : rssi > 20 ? 20 : rssi);
    *ev = (rt_event_t){ .kind = RT_EV_BLE, .cats = d->cats, .rssi = d->rssi };
    memcpy(ev->mac, mac, 6);
    snprintf(ev->text, sizeof(ev->text), "%s", d->name);
    return true;
}

bool rt_feed_ap(rt_feed_t *f, int64_t ms, const uint8_t bssid[6], const char *ssid, int rssi, rt_event_t *ev)
{
    rt_dev_t *d = dev_of(f, RT_EV_WIFI + 1, bssid, ms);
    char name[33];
    clean(name, sizeof(name), (const uint8_t *)ssid, strnlen(ssid, 32));
    if (strcmp(name, d->name)) { memcpy(d->name, name, sizeof(name)); d->cats = 0; d->hits = 0; }
    if (!d->hits) d->cats = rt_feed_cats(true, bssid, 0, d->name, NULL, 0);
    d->ms = ms;
    d->rssi = (int8_t)(rssi < -127 ? -127 : rssi > 20 ? 20 : rssi);
    *ev = (rt_event_t){ .kind = RT_EV_WIFI, .cats = d->cats, .rssi = d->rssi };
    memcpy(ev->mac, bssid, 6);
    snprintf(ev->text, sizeof(ev->text), "%s", d->name);
    return true;
}

bool rt_feed_decoded(const ls_decoded_t *d, rt_event_t *ev)
{
    memset(ev, 0, sizeof(*ev));
    switch (d->kind) {
    case LS_DECODED_P25: ev->kind = RT_EV_P25; ev->id = d->address; return d->address != 0;
    case LS_DECODED_PAGE: ev->kind = RT_EV_PAGE; break;
    case LS_DECODED_MESH: ev->kind = RT_EV_MESH; break;
    default: return false;
    }
    /* A replay in TIME MACHINE is not something happening now. */
    if (strstr(d->from, "replay")) return false;
    clean(ev->text, sizeof(ev->text), (const uint8_t *)d->text, strnlen(d->text, sizeof(d->text)));
    return ev->text[0] != 0;
}

bool rt_feed_log(rt_feed_t *f, const rt_event_t *ev, int64_t ms)
{
    if (ev->kind != RT_EV_BLE && ev->kind != RT_EV_WIFI) return true;
    rt_dev_t *d = dev_of(f, ev->kind + 1, ev->mac, ms);
    /* Back after a break: its first two again. */
    if (ms - d->logged_ms > 3 * LOG_MS) d->hits = 0;
    if (d->hits >= 2 && ms - d->logged_ms < LOG_MS) return false;
    if (d->hits < 255) d->hits++;
    d->logged_ms = ms;
    return true;
}

int rt_feed_near(const rt_feed_t *f, int64_t ms, uint8_t kind, const rt_dev_t **out, int cap)
{
    int n = 0;
    for (int i = 0; i < RT_DEVS; i++) {
        const rt_dev_t *d = &f->dev[i];
        if (d->src != kind + 1 || ms - d->ms > (kind == RT_EV_WIFI ? 120000 : 60000)) continue;
        int at = n < cap ? n++ : cap;
        for (; at > 0 && out[at - 1]->rssi < d->rssi; at--) if (at < cap) out[at] = out[at - 1];
        if (at < cap) out[at] = d;
    }
    return n;
}

/* -------------------------------------------- the mesh, the weather, apps -- */

bool rt_feed_node(rt_feed_t *f, int64_t ms, uint32_t id, const char *name, uint32_t heard, rt_event_t *ev)
{
    rt_node_t *d = &f->node[0];
    if (!f->mesh_ms) f->mesh_ms = ms ? ms : 1;
    for (int i = 0; i < RT_MESH; i++) {
        rt_node_t *k = &f->node[i];
        if (k->id == id) { d = k; break; }
        if (d->id && (!k->id || k->ms < d->ms)) d = k;
    }
    const bool fresh = d->id != id, first = ms - f->mesh_ms < 1000;
    if (!fresh && d->heard == heard) return false;
    const int64_t since = fresh ? f->mesh_ms : d->ms;
    if (fresh) memset(d, 0, sizeof(*d));
    d->id = id;
    d->heard = heard;
    clean(d->name, sizeof(d->name), (const uint8_t *)name, strnlen(name, sizeof(d->name) - 1));
    /* What the list held before we looked is old news; so is a node put back
       in it from a file, which has no time. */
    if (first || !heard) { d->ms = fresh ? f->mesh_ms : d->ms; return false; }
    d->ms = ms;
    if (!d->name[0]) return false;
    *ev = (rt_event_t){ .kind = RT_EV_NODE, .n = (int32_t)((ms - since) / 1000) };
    snprintf(ev->text, sizeof(ev->text), "%s", d->name);
    return true;
}

bool rt_feed_alert(rt_feed_t *f, const same_alert_t *a, const same_options_t *o, rt_event_t *ev)
{
    const bool first = !f->alert_seen;
    f->alert_seen = true;
    if (!a || !strcmp(a->header, f->alert)) return false;
    snprintf(f->alert, sizeof(f->alert), "%s", a->header);
    if (first || a->test || !same_matches(a, o)) return false;
    *ev = (rt_event_t){ .kind = RT_EV_ALERT };
    const char *name = same_event_name(a->event);
    snprintf(ev->text, sizeof(ev->text), "%s", name ? name : a->event);
    return true;
}

bool rt_feed_press(rt_feed_t *f, const aprs_packet_t *p, int n, bool fix, double lat, double lon, int64_t now_us, rt_event_t *ev)
{
    const aprs_packet_t *best = NULL;
    double near = 0;
    for (int i = 0; i < n; i++) {
        const char *who = p[i].name[0] ? p[i].name : p[i].call;
        if (!p[i].pressure_valid || p[i].pressure_tenths_hpa < 8000 || p[i].pressure_tenths_hpa > 11500 || now_us - p[i].heard_us > 5400000000LL) continue;
        if (!strncmp(who, f->station, sizeof(f->station) - 1)) { best = &p[i]; break; }
        const double d = fix && p[i].position ? rt_far_m(lat, lon, p[i].lat, p[i].lon) : 1e9;
        if (!best || d < near || (d == near && p[i].heard_us > best->heard_us)) { best = &p[i]; near = d; }
    }
    if (!best || best->heard_us == f->station_us) return false;
    f->station_us = best->heard_us;
    snprintf(f->station, sizeof(f->station), "%.11s", best->name[0] ? best->name : best->call);
    uint32_t h = 2166136261u;
    for (const char *c = f->station; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    *ev = (rt_event_t){ .kind = RT_EV_PRESS, .n = best->pressure_tenths_hpa, .id = h };
    snprintf(ev->text, sizeof(ev->text), "%s", f->station);
    return true;
}

bool rt_feed_said(rt_feed_t *f, const char *app, uint32_t type, const char *data, size_t len, rt_event_t *ev)
{
    char b[120], word[48];
    if (!len || len >= sizeof(b)) return false;
    memcpy(b, data, len);
    b[len] = 0;
    char *say = strchr(b, ' ');
    if (say) *say++ = 0;
    if (!rt_word_ok(b, 24) || !rt_word_ok(app, 24)) return false;
    snprintf(word, sizeof(word), "%.23s/%.23s", app, b);
    if (type == 1) {
        *ev = (rt_event_t){ .kind = RT_EV_SAYS };
        snprintf(ev->text, sizeof(ev->text), "%s ", word);
        const size_t k = strlen(ev->text);
        clean(ev->text + k, sizeof(ev->text) - k, (const uint8_t *)(say ? say : ""), say ? strlen(say) : 0);
        if (!ev->text[k]) ev->text[k - 1] = 0;
        return true;
    }
    if (type != 2 && type != 3) return false;
    int i = 0;
    while (i < f->offers && strcmp(f->offer[i].word, word)) i++;
    if (i == RT_OFFERS) return false;
    if (i == f->offers) f->offers++;
    f->offer[i].act = type == 3;
    snprintf(f->offer[i].word, sizeof(f->offer[i].word), "%s", word);
    clean(f->offer[i].label, sizeof(f->offer[i].label), (const uint8_t *)(say ? say : b), strlen(say ? say : b));
    return false;
}
