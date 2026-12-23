/* lap_blelist (app-sdk/lib): the Bluetooth LE device list BLE EXPLORER's
   SCAN shows. An advert's kind and shape; rotating addresses merged into one
   row by that shape while public and static ones keep their own; a room
   flooding hundreds of adverts staying a short list; the order holding
   still while the cursor moves and while held; age-out sparing the pick;
   the filters; the sorts; the advert copied for sending. */
#include "ls_test.h"
#include "lap_blelist.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static lap_bl_t L;

/* An Apple nearby-info advert (phone): flags, then 4c 00 10 05 <5 bytes that change>. */
static int apple_nearby(uint8_t *p, uint8_t salt)
{
    const uint8_t a[] = {2, 1, 0x1a, 10, 0xff, 0x4c, 0x00, 0x10, 0x05, salt, (uint8_t)(salt * 3), 0x1c, (uint8_t)(salt ^ 0x55), 0x08};
    memcpy(p, a, sizeof(a));
    return (int)sizeof(a);
}
static int apple_findmy(uint8_t *p, uint8_t salt)
{
    uint8_t a[31] = {30, 0xff, 0x4c, 0x00, 0x12, 25};
    for (int i = 6; i < 31; i++) a[i] = (uint8_t)(salt + i);
    memcpy(p, a, sizeof(a));
    return 31;
}
static void rnd_addr(uint8_t a[6], unsigned i)    /* resolvable private: top bits 01 */
{
    a[0] = (uint8_t)i; a[1] = (uint8_t)(i >> 8); a[2] = 0x33; a[3] = 0x44; a[4] = (uint8_t)(i * 7); a[5] = 0x40 | (uint8_t)(i & 0x3f);
}
static int heard(const uint8_t a[6], uint8_t type, int rssi, const uint8_t *p, int n, uint32_t now)
{
    bool made;
    return lap_bl_heard(&L, a, type, rssi, p, (size_t)n, false, now, -1, &made);
}

LS_CASE(blelist_kinds_from_the_advert) {
    lap_bl_ad_t o;
    uint8_t p[31];
    apple_findmy(p, 1);
    LS_CHECK(lap_bl_parse(p, 31, &o));
    LS_EQ_INT(o.kind, LAP_BL_K_TRACKER);
    LS_EQ_INT(o.company, 0x004C);
    LS_EQ_INT(o.sub, 0x12);
    apple_nearby(p, 1);
    lap_bl_parse(p, 14, &o);
    LS_EQ_INT(o.kind, LAP_BL_K_PHONE);
    const uint8_t pods[] = {2, 1, 6, 8, 0xff, 0x4c, 0x00, 0x07, 0x03, 0x01, 0x0e, 0x20};
    lap_bl_parse(pods, sizeof(pods), &o);
    LS_EQ_INT(o.kind, LAP_BL_K_AUDIO);
    const uint8_t ibeacon[] = {26, 0xff, 0x4c, 0x00, 0x02, 0x15, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 0, 1, 0, 2, 0xc5};
    lap_bl_parse(ibeacon, sizeof(ibeacon), &o);
    LS_EQ_INT(o.kind, LAP_BL_K_BEACON);
    const uint8_t tile[] = {2, 1, 6, 3, 3, 0xed, 0xfe};
    lap_bl_parse(tile, sizeof(tile), &o);
    LS_EQ_INT(o.kind, LAP_BL_K_TRACKER);
    LS_EQ_INT(o.svc, 0xFEED);
    const uint8_t hr[] = {2, 1, 6, 3, 3, 0x0d, 0x18, 6, 9, 'P', 'o', 'l', 'a', 'r'};
    lap_bl_parse(hr, sizeof(hr), &o);
    LS_EQ_INT(o.kind, LAP_BL_K_WEAR);
    LS_EQ_STR(o.name, "Polar");
    LS_EQ_INT(o.name_type, 0x09);
    const uint8_t watch_look[] = {3, 0x19, 0xc1, 0x00};
    lap_bl_parse(watch_look, sizeof(watch_look), &o);
    LS_EQ_INT(o.kind, LAP_BL_K_WEAR);
    const uint8_t ms_phone[] = {6, 0xff, 0x06, 0x00, 0x01, 0x28, 0x20};   /* Microsoft, Android device (8) */
    lap_bl_parse(ms_phone, sizeof(ms_phone), &o);
    LS_EQ_INT(o.kind, LAP_BL_K_PHONE);
    const uint8_t fmdn[] = {3, 3, 0xaa, 0xfe, 5, 0x16, 0xaa, 0xfe, 0x41, 0x99};
    lap_bl_parse(fmdn, sizeof(fmdn), &o);
    LS_EQ_INT(o.kind, LAP_BL_K_TRACKER);
    const uint8_t named[] = {5, 9, 'L', 'a', 'm', 'p'};
    lap_bl_parse(named, sizeof(named), &o);
    LS_EQ_INT(o.kind, LAP_BL_K_OTHER);
    const uint8_t blank[] = {2, 1, 6};
    lap_bl_parse(blank, sizeof(blank), &o);
    LS_EQ_INT(o.kind, LAP_BL_K_UNKNOWN);
    LS_CHECK(o.fp != 0);
    const uint8_t broken[] = {2, 1, 6, 9, 9, 'x'};
    LS_CHECK(!lap_bl_parse(broken, sizeof(broken), &o));
    LS_EQ_STR(lap_bl_kind_word(LAP_BL_K_WEAR), "wearable");
    LS_EQ_INT(lap_bl_kind_letter(LAP_BL_K_TRACKER), 'T');
    LS_EQ_INT(lap_bl_kind_letter(LAP_BL_K_UNKNOWN), '?');
}

LS_CASE(blelist_shape_ignores_the_bytes_that_change) {
    lap_bl_ad_t a, b, c;
    uint8_t p[31], q[31];
    apple_nearby(p, 1);
    apple_nearby(q, 200);
    lap_bl_parse(p, 14, &a);
    lap_bl_parse(q, 14, &b);
    LS_EQ_UINT(a.fp, b.fp);
    apple_findmy(q, 9);
    lap_bl_parse(q, 31, &c);
    LS_CHECK(c.fp != a.fp);
    /* a name is part of the shape */
    const uint8_t n1[] = {2, 1, 6, 4, 9, 'A', 'B', 'C'}, n2[] = {2, 1, 6, 4, 9, 'A', 'B', 'D'};
    lap_bl_parse(n1, sizeof(n1), &a);
    lap_bl_parse(n2, sizeof(n2), &b);
    LS_CHECK(a.fp != b.fp);
}

LS_CASE(blelist_rotating_addresses_make_one_row) {
    lap_bl_init(&L);
    uint8_t p[31], a[6];
    uint32_t t = 1000;
    for (unsigned i = 0; i < 30; i++) {
        rnd_addr(a, i);
        const int n = apple_nearby(p, (uint8_t)i);
        LS_CHECK(heard(a, 1, -60, p, n, t += 100) >= 0);
    }
    LS_EQ_INT(lap_bl_count(&L), 1);
    const lap_bl_row_t *r = &L.row[L.ord[0]];
    LS_EQ_INT(r->naddr, 30);
    LS_EQ_UINT(L.merged, 29);
    LS_EQ_INT(r->count, 30);
    LS_EQ_INT(lap_bl_live(r, t), LAP_BL_ADDRS);     /* the last four, all heard just now */
    LS_EQ_INT(r->kind, LAP_BL_K_PHONE);
    rnd_addr(a, 29);
    LS_CHECK(!memcmp(r->addr, a, 6));               /* CONNECT dials the address heard last */
    /* the same address again: the same row, no new address */
    heard(a, 1, -61, p, 14, t += 100);
    LS_EQ_INT(L.row[L.ord[0]].naddr, 30);
    /* an earlier address of the row, still in its memory: the same row */
    rnd_addr(a, 27);
    LS_EQ_INT(heard(a, 1, -61, p, 14, t += 100), L.ord[0]);
    LS_EQ_INT(lap_bl_count(&L), 1);
}

LS_CASE(blelist_public_and_static_addresses_keep_their_rows) {
    lap_bl_init(&L);
    uint8_t p[31];
    const int n = apple_nearby(p, 3);
    for (int i = 0; i < 5; i++) {
        uint8_t pub[6] = {(uint8_t)i, 1, 2, 3, 4, 5};
        heard(pub, 0, -50, p, n, 1000 + i);
    }
    LS_EQ_INT(lap_bl_count(&L), 5);
    for (int i = 0; i < 4; i++) {
        uint8_t st[6] = {(uint8_t)i, 1, 2, 3, 4, 0xC5};   /* random static: top bits 11 */
        heard(st, 1, -50, p, n, 2000 + i);
    }
    LS_EQ_INT(lap_bl_count(&L), 9);
    LS_EQ_UINT(L.merged, 0);
}

/* A busy room: hundreds of adverts a second from phones, earbuds and tags
   that change address, and a few public devices. */
LS_CASE(blelist_a_flooded_room_stays_short) {
    lap_bl_init(&L);
    uint8_t p[31], a[6];
    uint32_t t = 1000;
    unsigned addr = 0;
    for (int round = 0; round < 600; round++) {
        const int shape = round % 6;
        int n;
        if (shape == 0) n = apple_nearby(p, (uint8_t)round);
        else if (shape == 1) n = apple_findmy(p, (uint8_t)round);
        else if (shape == 2) { const uint8_t pods[] = {2, 1, 6, 8, 0xff, 0x4c, 0x00, 0x07, 0x03, 0x01, (uint8_t)round, 0x20}; memcpy(p, pods, sizeof(pods)); n = sizeof(pods); }
        else if (shape == 3) { const uint8_t ms[] = {30, 0xff, 0x06, 0x00, 0x01, 0x09, 0x20, (uint8_t)round}; memcpy(p, ms, sizeof(ms)); n = sizeof(ms); p[0] = 7; n = 8; }
        else if (shape == 4) { const uint8_t fp[] = {2, 1, 6, 6, 0x16, 0x2c, 0xfe, 0x01, 0x02, (uint8_t)round}; memcpy(p, fp, sizeof(fp)); n = sizeof(fp); }
        else { const uint8_t pub[6] = {(uint8_t)(round % 10), 9, 9, 9, 9, 0x10}; const uint8_t tv[] = {5, 9, 'T', 'V', '-', (uint8_t)('0' + round % 10)}; heard(pub, 0, -70, tv, sizeof(tv), t += 3); continue; }
        if (round % 4 == 0) addr++;             /* every few adverts someone takes a new address */
        rnd_addr(a, addr * 6 + (unsigned)shape);
        LS_CHECK(heard(a, 1, -55 - shape, p, n, t += 3) >= 0);
    }
    lap_bl_tick(&L, t, -1);
    LS_CHECK_MSG(lap_bl_count(&L) <= 16, "%d rows", lap_bl_count(&L));
    LS_EQ_INT(L.nview, lap_bl_count(&L));
    LS_CHECK(L.adverts == 600);
    LS_CHECK(L.merged > 100);
}

LS_CASE(blelist_order_holds_while_the_cursor_moves) {
    lap_bl_init(&L);
    const uint8_t ad[] = {2, 1, 6};
    uint8_t a[6] = {1, 2, 3, 4, 5, 0x10};
    uint32_t t = 10000;
    for (int i = 0; i < 4; i++) { a[0] = (uint8_t)i; heard(a, 0, -80 + i * 10, ad, 3, t); }   /* -80 -70 -60 -50 */
    lap_bl_tick(&L, t, -1);
    LS_EQ_INT(L.view[0], 3);                    /* strongest first */
    LS_EQ_INT(L.view[3], 0);
    /* the cursor moves; the weakest turns loudest */
    lap_bl_touch(&L, t + 100);
    a[0] = 0;
    for (int k = 0; k < 20; k++) heard(a, 0, -30, ad, 3, t + 200 + k);
    lap_bl_tick(&L, t + 2500, -1);
    LS_EQ_INT(L.view[0], 3);                    /* still where it was */
    LS_EQ_INT(L.view[3], 0);
    lap_bl_tick(&L, t + 100 + LAP_BL_SETTLE_MS - 1, -1);
    LS_EQ_INT(L.view[0], 3);                    /* not settled yet */
    /* settled, and the last sort long enough ago: now it moves */
    lap_bl_tick(&L, t + 100 + (LAP_BL_SETTLE_MS > LAP_BL_SORT_MS ? LAP_BL_SETTLE_MS : LAP_BL_SORT_MS), -1);
    LS_EQ_INT(L.view[0], 0);
    /* two rows a dB or two apart never swap */
    lap_bl_init(&L);
    a[0] = 1; heard(a, 0, -60, ad, 3, t);
    a[0] = 2; heard(a, 0, -58, ad, 3, t);
    lap_bl_tick(&L, t, -1);
    LS_EQ_INT(L.row[L.view[0]].addr[0], 1);
    for (int k = 0; k < 10; k++) {
        a[0] = 1; heard(a, 0, k & 1 ? -61 : -59, ad, 3, t + 3000u * (unsigned)(k + 1));
        a[0] = 2; heard(a, 0, k & 1 ? -57 : -59, ad, 3, t + 3000u * (unsigned)(k + 1));
        lap_bl_tick(&L, t + 3000u * (unsigned)(k + 1), -1);
        LS_EQ_INT(L.row[L.view[0]].addr[0], 1);
    }
}

LS_CASE(blelist_hold_freezes_rows_and_order) {
    lap_bl_init(&L);
    const uint8_t ad[] = {2, 1, 6};
    uint8_t a[6] = {1, 2, 3, 4, 5, 0x10};
    for (int i = 0; i < 3; i++) { a[0] = (uint8_t)i; heard(a, 0, -70, ad, 3, 1000); }
    lap_bl_tick(&L, 1000, -1);
    L.hold = true;
    a[0] = 9;
    LS_EQ_INT(heard(a, 0, -20, ad, 3, 2000), -1);
    LS_EQ_UINT(L.held_out, 1);
    a[0] = 2;
    for (int k = 0; k < 10; k++) heard(a, 0, -20, ad, 3, 2000 + k);
    lap_bl_tick(&L, 300000, -1);                /* long after: nothing aged out, nothing moved */
    LS_EQ_INT(L.nview, 3);
    LS_EQ_INT(L.row[L.view[2]].addr[0], 2);
    L.hold = false;
    lap_bl_tick(&L, 300001, 1);
    LS_EQ_INT(lap_bl_count(&L), 1);             /* released: the stale ones go, the pick stays */
    LS_EQ_INT(L.view[0], 1);
}

LS_CASE(blelist_age_out_spares_the_pick) {
    lap_bl_init(&L);
    L.age_ms = 30000;
    const uint8_t ad[] = {2, 1, 6};
    uint8_t a[6] = {1, 2, 3, 4, 5, 0x10};
    for (int i = 0; i < 3; i++) { a[0] = (uint8_t)i; heard(a, 0, -70, ad, 3, 1000); }
    a[0] = 2;
    heard(a, 0, -70, ad, 3, 25000);
    lap_bl_tick(&L, 40000, 0);
    LS_EQ_INT(lap_bl_count(&L), 2);             /* row 1 went; 0 is the pick, 2 was heard */
    LS_CHECK(L.used[0] && !L.used[1] && L.used[2]);
    L.age_ms = 0;                               /* never */
    lap_bl_tick(&L, 900000, -1);
    LS_EQ_INT(lap_bl_count(&L), 2);
}

LS_CASE(blelist_full_table_drops_the_longest_unheard_not_the_pick) {
    lap_bl_init(&L);
    const uint8_t ad[] = {2, 1, 6};
    uint8_t a[6] = {0, 0, 3, 4, 5, 0x10};
    for (int i = 0; i < LAP_BL_MAX; i++) { a[0] = (uint8_t)i; heard(a, 0, -70, ad, 3, 1000u + (unsigned)i); }
    a[0] = 200;
    bool made;
    const int s = lap_bl_heard(&L, a, 0, -70, ad, 3, false, 5000, 0, &made);
    LS_CHECK(made && s == 1);                   /* slot 0 is oldest but picked: slot 1 goes */
    LS_EQ_INT(lap_bl_count(&L), LAP_BL_MAX);
    LS_EQ_UINT(L.evicted, 1);
}

static const char *label(const lap_bl_row_t *r, char *buf, size_t cap)
{
    if (r->name[0]) return r->name;
    if (r->company != 0xFFFF) { snprintf(buf, cap, "(maker %04x)", r->company); return buf; }
    return NULL;
}
LS_CASE(blelist_filters_and_sorts) {
    lap_bl_init(&L);
    L.label = label;
    uint8_t p[31], a[6] = {1, 2, 3, 4, 5, 0x10};
    const uint8_t zed[] = {4, 9, 'z', 'e', 'd'}, amy[] = {4, 9, 'A', 'm', 'y'}, mk[] = {4, 0xff, 0x34, 0x12, 1}, blank[] = {2, 1, 6};
    a[0] = 0; heard(a, 0, -40, zed, sizeof(zed), 1000);
    a[0] = 1; heard(a, 0, -90, amy, sizeof(amy), 2000);
    a[0] = 2; heard(a, 0, -50, mk, sizeof(mk), 3000);
    a[0] = 3; heard(a, 0, -60, blank, sizeof(blank), 4000);
    a[0] = 4; heard(a, 0, -65, p, apple_findmy(p, 1), 5000);
    lap_bl_tick(&L, 5000, -1);
    LS_EQ_INT(L.nview, 5);
    L.named = true; lap_bl_dirty(&L); lap_bl_tick(&L, 5001, -1);
    LS_EQ_INT(L.nview, 2);                      /* "(maker 1234)" is a guess, not a name */
    L.named = false; L.strong = true; lap_bl_dirty(&L); lap_bl_tick(&L, 5002, -1);
    LS_EQ_INT(L.nview, 4);                      /* -90 is out */
    L.strong = false; L.kinds = 1u << LAP_BL_K_TRACKER; lap_bl_dirty(&L); lap_bl_tick(&L, 5003, -1);
    LS_EQ_INT(L.nview, 1);
    LS_EQ_INT(L.row[L.view[0]].addr[0], 4);
    L.kinds = 1u << LAP_BL_K_UNKNOWN; lap_bl_dirty(&L); lap_bl_tick(&L, 5004, -1);
    LS_EQ_INT(L.nview, 1);
    LS_EQ_INT(L.row[L.view[0]].addr[0], 3);
    L.kinds = 0;
    L.sort = LAP_BL_SORT_NAME; L.sorted = 0; lap_bl_tick(&L, 9000, -1);
    LS_EQ_INT(L.row[L.view[0]].addr[0], 1);     /* Amy, zed, then the guesses, then the nameless */
    LS_EQ_INT(L.row[L.view[1]].addr[0], 0);
    LS_EQ_INT(L.row[L.view[2]].addr[0], 4);     /* (maker 004c) */
    LS_EQ_INT(L.row[L.view[3]].addr[0], 2);     /* (maker 1234) */
    LS_EQ_INT(L.row[L.view[4]].addr[0], 3);
    L.sort = LAP_BL_SORT_NEW; L.sorted = 0; lap_bl_tick(&L, 12000, -1);
    LS_EQ_INT(L.row[L.view[0]].addr[0], 4);
    LS_EQ_INT(L.row[L.view[4]].addr[0], 0);
    LS_CHECK(lap_bl_is_new(&L.row[L.view[0]], 12000));
    LS_CHECK(!lap_bl_is_new(&L.row[L.view[4]], 1000 + LAP_BL_NEW_MS));
    LS_EQ_INT(lap_bl_view_index(&L, L.view[2]), 2);
    LS_EQ_STR(lap_bl_sort_word(LAP_BL_SORT_NEW), "NEWEST");
}

LS_CASE(blelist_names_scan_responses_and_the_copy) {
    lap_bl_init(&L);
    uint8_t a[6] = {1, 2, 3, 4, 5, 0x10};
    const uint8_t rsp[] = {6, 9, 'S', 'h', 'a', 'r', 'k'};
    bool made;
    LS_EQ_INT(lap_bl_heard(&L, a, 0, -50, rsp, sizeof(rsp), true, 100, -1, &made), -1);    /* nobody listed yet */
    const uint8_t adv[] = {2, 1, 6, 3, 8, 'S', 'h', 3, 3, 0x0f, 0x18, 0, 0, 0};          /* zero padding after */
    const int s = lap_bl_heard(&L, a, 0, -50, adv, sizeof(adv), false, 200, -1, &made);
    LS_CHECK(made && s >= 0);
    LS_EQ_STR(L.row[s].name, "Sh");
    LS_EQ_INT(L.row[s].adv_len, 11);            /* the padding left out */
    LS_EQ_INT(lap_bl_heard(&L, a, 0, -50, rsp, sizeof(rsp), true, 300, -1, &made), s);
    LS_EQ_STR(L.row[s].name, "Shark");
    LS_EQ_INT(L.row[s].rsp_len, 7);
    lap_bl_heard(&L, a, 0, -50, adv, sizeof(adv), false, 400, -1, &made);
    LS_EQ_STR(L.row[s].name, "Shark");          /* the short name never takes over again */
    LS_EQ_INT(L.row[s].svc, 0x180F);
    uint8_t big[40], out[LAP_BL_AD];
    for (int i = 0; i < 4; i++) { big[i * 10] = 9; big[i * 10 + 1] = 0xff; memset(big + i * 10 + 2, i, 8); }
    LS_EQ_INT(lap_bl_ad_clean(big, sizeof(big), out), 30);  /* three records fit, the fourth would not */
    const uint8_t bad[] = {2, 1, 6, 9, 9, 'x'};
    LS_EQ_INT(lap_bl_ad_clean(bad, sizeof(bad), out), 3);
}

