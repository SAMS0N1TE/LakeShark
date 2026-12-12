#include "ls_test.h"
#include <string.h>
#include <stdlib.h>
#include "ls_tshare.h"

static ls_lora_cfg_t mc_cfg(void)
{
    ls_lora_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.freq_hz = 910525000u;
    c.sf = 7;
    c.bw_hz = 62500;
    c.cr = 5;
    c.power_dbm = 22;
    c.preamble = 32;
    c.sync_word = 0x12;
    c.crc_on = true;
    c.cal_min_mhz = 902;
    c.cal_max_mhz = 928;
    return c;
}

static ls_lora_cfg_t mt_cfg(void)
{
    ls_lora_cfg_t c = mc_cfg();
    LS_CHECK(ls_tshare_mt_preset("MediumFast", &c));
    return c;
}

LS_CASE(airtime_follows_the_semtech_formula)
{
    ls_lora_cfg_t c = mc_cfg();
    c.sf = 7; c.bw_hz = 125000; c.preamble = 8; c.cr = 5;
    LS_EQ_INT(ls_tshare_symbol_us(&c), 1024);
    LS_EQ_INT(ls_tshare_toa_us(&c, 10), 41216);
    c.sf = 12; c.bw_hz = 125000; c.cr = 8;
    LS_EQ_INT(ls_tshare_symbol_us(&c), 32768);
    LS_EQ_INT(ls_tshare_toa_us(&c, 20), 1712128);
    LS_EQ_INT(ls_tshare_toa_us(NULL, 10), 0);
}

LS_CASE(us_presets_land_on_the_meshtastic_slots)
{
    ls_lora_cfg_t c = mc_cfg();
    LS_CHECK(ls_tshare_mt_preset("MediumFast", &c));
    LS_EQ_INT(c.freq_hz, 913125000);
    LS_EQ_INT(c.sf, 9);
    LS_EQ_INT(c.bw_hz, 250000);
    LS_EQ_INT(c.preamble, 16);
    LS_EQ_INT(c.sync_word, 0x2B);
    LS_EQ_INT(c.power_dbm, 22);
    LS_EQ_INT(c.cal_min_mhz, 902);
    LS_CHECK(ls_tshare_mt_preset("longfast", &c));
    LS_EQ_INT(c.freq_hz, 906875000);
    LS_EQ_INT(c.sf, 11);
    LS_CHECK(!ls_tshare_mt_preset("NoSuch", &c));
    LS_CHECK(ls_tshare_mt_preset("SHORTTURBO", &c));
    LS_EQ_UINT(c.bw_hz, 500000);
    LS_CHECK(!ls_tshare_mt_preset("MediumFas", &c));
    LS_CHECK(!ls_tshare_mt_preset(NULL, &c));
    static const char *const names[] = { "LongFast", "MediumFast", "MediumSlow", "LongMod",
                                         "LongSlow", "ShortFast", "ShortSlow", "ShortTurbo" };
    for (int i = 0; i < 8; i++) {
        LS_CHECK(ls_tshare_mt_preset(names[i], &c));
        uint32_t h = 5381u;
        for (const char *p = names[i]; *p; p++) h = h * 33u + (uint8_t)*p;
        const uint32_t n = 26000000u / c.bw_hz;
        LS_EQ_UINT(c.freq_hz, 902000000u + c.bw_hz / 2u + (h % n) * c.bw_hz);
    }
}

LS_CASE(plan_balances_the_loss_windows_of_both_preambles)
{
    const ls_lora_cfg_t mc = mc_cfg(), mt = mt_cfg();
    const uint32_t ts_mc = ls_tshare_symbol_us(&mc), ts_mt = ls_tshare_symbol_us(&mt);
    ls_tshare_plan_t p;
    ls_tshare_plan(&mc, &mt, LS_TSHARE_HOP_US, 4, &p);
    LS_EQ_INT(p.detect_syms, 4);
    LS_EQ_INT(p.expect_pm[LS_TSHARE_MC], 1000);
    LS_EQ_INT(p.expect_pm[LS_TSHARE_MT], 1000);
    LS_EQ_INT(ls_tshare_loss_us(16u * ts_mt, 4u * ts_mt, p.dwell_us[LS_TSHARE_MC] + 2 * LS_TSHARE_HOP_US), 0);
    LS_EQ_INT(ls_tshare_loss_us(32u * ts_mc, 4u * ts_mc, p.dwell_us[LS_TSHARE_MT] + 2 * LS_TSHARE_HOP_US), 0);
    LS_CHECK(p.dwell_us[LS_TSHARE_MC] >= 5u * ts_mc);
    ls_tshare_plan(&mc, &mt, LS_TSHARE_HOP_US, 6, &p);
    LS_CHECK(p.expect_pm[LS_TSHARE_MT] < 1000);
    LS_CHECK(p.expect_pm[LS_TSHARE_MT] > 850);
    LS_CHECK(abs((int)p.expect_pm[LS_TSHARE_MC] - (int)p.expect_pm[LS_TSHARE_MT]) <= 20);
    LS_CHECK(p.dwell_us[LS_TSHARE_MC] >= 7u * ts_mc);
    LS_CHECK(p.hold_us[LS_TSHARE_MC] > ls_tshare_toa_us(&mc, 255));
    LS_CHECK(p.wait_us[LS_TSHARE_MT] > 16u * ts_mt);
    ls_tshare_plan(&mc, &mt, LS_TSHARE_HOP_US, 0, &p);
    LS_EQ_INT(p.detect_syms, LS_TSHARE_DETECT_SYMS);
    LS_EQ_INT(ls_tshare_loss_us(100, 10, 50), 0);
    LS_EQ_INT(ls_tshare_loss_us(30, 10, 20), 10);
}

static uint8_t t_detect = LS_TSHARE_DETECT_SYMS;

static ls_tshare_t fresh(uint8_t mode)
{
    ls_tshare_t s;
    memset(&s, 0, sizeof(s));
    const ls_lora_cfg_t mc = mc_cfg(), mt = mt_cfg();
    ls_tshare_plan(&mc, &mt, LS_TSHARE_HOP_US, t_detect, &s.plan);
    ls_tshare_begin(&s, mode, LS_TSHARE_MC, 0);
    return s;
}

LS_CASE(dwell_ends_in_a_hop_and_the_slots_alternate)
{
    ls_tshare_t s = fresh(LS_TSHARE_ON);
    const int64_t d = s.plan.dwell_us[LS_TSHARE_MC];
    LS_EQ_INT(ls_tshare_step(&s, d - 1, 0), LS_TSHARE_STAY);
    LS_EQ_INT(ls_tshare_step(&s, d, 0), LS_TSHARE_HOP);
    LS_EQ_INT(ls_tshare_target(&s), LS_TSHARE_MT);
    ls_tshare_hopped(&s, d, true);
    LS_EQ_INT(s.slot, LS_TSHARE_MT);
    LS_EQ_INT(ls_tshare_step(&s, d + s.plan.dwell_us[LS_TSHARE_MT], 0), LS_TSHARE_HOP);
    ls_tshare_hopped(&s, d + s.plan.dwell_us[LS_TSHARE_MT], false);
    LS_EQ_INT(s.slot, LS_TSHARE_MT);
    LS_EQ_INT(s.hop_fail, 1);
    LS_EQ_INT(s.st[LS_TSHARE_MT].visits, 1);
    LS_EQ_INT(s.st[LS_TSHARE_MC].visits, 1);
}

LS_CASE(a_preamble_holds_the_slot_and_a_frame_releases_it)
{
    ls_tshare_t s = fresh(LS_TSHARE_ON);
    const int64_t d = s.plan.dwell_us[LS_TSHARE_MC];
    LS_EQ_INT(ls_tshare_step(&s, d - 10, LS_LORA_PREAMBLE), LS_TSHARE_STAY);
    LS_CHECK(ls_tshare_holding(&s));
    LS_EQ_INT(ls_tshare_step(&s, d + 5000, LS_LORA_PREAMBLE), LS_TSHARE_STAY);
    LS_EQ_INT(ls_tshare_step(&s, d + 40000, LS_LORA_PREAMBLE | LS_LORA_HEADER), LS_TSHARE_STAY);
    LS_EQ_INT(ls_tshare_step(&s, d + 300000, LS_LORA_HEADER), LS_TSHARE_STAY);
    LS_EQ_INT(ls_tshare_step(&s, d + 310000, LS_LORA_END), LS_TSHARE_FETCH);
    ls_tshare_got(&s, 40);
    LS_CHECK(!ls_tshare_holding(&s));
    LS_EQ_INT(s.st[LS_TSHARE_MC].frames, 1);
    LS_EQ_INT(s.st[LS_TSHARE_MC].holds, 1);
    LS_EQ_INT(ls_tshare_step(&s, d + 310001, 0), LS_TSHARE_HOP);
    ls_tshare_got(&s, -1);
    LS_EQ_INT(s.st[LS_TSHARE_MC].bad, 1);
}

LS_CASE(a_false_preamble_times_out_once_and_is_not_held_again)
{
    ls_tshare_t s = fresh(LS_TSHARE_ON);
    LS_EQ_INT(ls_tshare_step(&s, 1000, LS_LORA_PREAMBLE), LS_TSHARE_STAY);
    const int64_t gone = 1000 + s.plan.wait_us[LS_TSHARE_MC];
    LS_EQ_INT(ls_tshare_step(&s, gone, LS_LORA_PREAMBLE), LS_TSHARE_HOP);
    LS_EQ_INT(s.st[LS_TSHARE_MC].lost, 1);
    LS_CHECK(!ls_tshare_holding(&s));
    ls_tshare_hopped(&s, gone, true);
    LS_EQ_INT(ls_tshare_step(&s, gone + 10, LS_LORA_PREAMBLE), LS_TSHARE_STAY);
    LS_CHECK(ls_tshare_holding(&s));
    LS_EQ_INT(s.st[LS_TSHARE_MT].holds, 1);
}

LS_CASE(a_header_without_an_end_gives_up_after_the_longest_frame)
{
    ls_tshare_t s = fresh(LS_TSHARE_ON);
    LS_EQ_INT(ls_tshare_step(&s, 0, LS_LORA_HEADER), LS_TSHARE_STAY);
    LS_EQ_INT(ls_tshare_step(&s, s.plan.hold_us[LS_TSHARE_MC] - 1, LS_LORA_HEADER), LS_TSHARE_STAY);
    LS_EQ_INT(ls_tshare_step(&s, s.plan.hold_us[LS_TSHARE_MC], LS_LORA_HEADER), LS_TSHARE_HOP);
    LS_EQ_INT(s.st[LS_TSHARE_MC].lost, 1);
}

LS_CASE(pinned_modes_go_to_their_slot_and_stay_there)
{
    ls_tshare_t s = fresh(LS_TSHARE_PIN_MT);
    LS_EQ_INT(ls_tshare_step(&s, 0, 0), LS_TSHARE_HOP);
    ls_tshare_hopped(&s, 0, true);
    LS_EQ_INT(s.slot, LS_TSHARE_MT);
    LS_EQ_INT(ls_tshare_step(&s, 10000000, 0), LS_TSHARE_STAY);
    LS_EQ_INT(ls_tshare_step(&s, 10000001, LS_LORA_END), LS_TSHARE_FETCH);
    s = fresh(LS_TSHARE_PIN_MC);
    LS_EQ_INT(ls_tshare_step(&s, 10000000, 0), LS_TSHARE_STAY);
    s = fresh(LS_TSHARE_OFF);
    LS_EQ_INT(ls_tshare_step(&s, 10000000, LS_LORA_END), LS_TSHARE_STAY);
}

LS_CASE(time_on_each_slot_adds_up)
{
    ls_tshare_t s = fresh(LS_TSHARE_ON);
    ls_tshare_hopped(&s, 300, true);
    ls_tshare_hopped(&s, 1000, true);
    LS_EQ_INT(ls_tshare_permille(&s, LS_TSHARE_MC, 1000), 300);
    LS_EQ_INT(ls_tshare_permille(&s, LS_TSHARE_MT, 1000), 700);
    LS_EQ_INT(ls_tshare_permille(&s, LS_TSHARE_MC, 2000), 650);
    LS_EQ_INT(ls_tshare_permille(&s, 2, 2000), 0);
}

LS_CASE(meshtastic_header_fields_come_from_the_clear_bytes)
{
    const uint8_t b[20] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x7E, 0x80, 0xE7, 0xC3, 0x01, 0x02, 0x03, 0x04,
                            (uint8_t)((3 << 5) | (1 << 3) | 2), 0x08, 0x00, 0x00, 1, 2, 3, 4 };
    ls_tshare_mt_hdr_t h;
    LS_CHECK(ls_tshare_mt_header(b, sizeof(b), &h));
    LS_EQ_INT(h.dest, 0xFFFFFFFFu);
    LS_EQ_INT(h.from, 0xC3E7807Eu);
    LS_EQ_INT(h.id, 0x04030201u);
    LS_EQ_INT(h.hop_limit, 2);
    LS_EQ_INT(h.hop_start, 3);
    LS_EQ_INT(h.want_ack, 1);
    LS_EQ_INT(h.chash, 8);
    LS_CHECK(!ls_tshare_mt_header(b, 15, &h));
    uint8_t z[16] = { 0 };
    LS_CHECK(!ls_tshare_mt_header(z, 16, &h));
}

LS_CASE(meshcore_frames_give_the_advert_key_and_a_path_free_id)
{
    uint8_t a[48];
    memset(a, 0, sizeof(a));
    a[0] = (uint8_t)((4 << 2) | 1);
    a[1] = 0;
    a[2] = 0xAA; a[3] = 0xBB; a[4] = 0xCC; a[5] = 0xDD;
    for (int i = 6; i < 48; i++) a[i] = (uint8_t)i;
    uint32_t from = 1, id = 0, id2 = 0;
    uint8_t type = 0;
    LS_CHECK(ls_tshare_mc_frame(a, sizeof(a), &from, &id, &type));
    LS_EQ_INT(from, 0xDDCCBBAAu);
    LS_EQ_INT(type, 4);
    uint8_t r[50];
    r[0] = a[0];
    r[1] = 2;
    r[2] = 0x11; r[3] = 0x22;
    memcpy(r + 4, a + 2, 46);
    LS_CHECK(ls_tshare_mc_frame(r, sizeof(r), &from, &id2, &type));
    LS_EQ_INT(id2, id);
    LS_EQ_INT(from, 0xDDCCBBAAu);
    uint8_t t[12] = { (uint8_t)((2 << 2) | 0), 1, 2, 3, 4, (uint8_t)((1 << 6) | 1), 9, 9, 7, 7, 7, 7 };
    LS_CHECK(ls_tshare_mc_frame(t, sizeof(t), &from, &id, &type));
    LS_EQ_INT(from, 0);
    LS_EQ_INT(type, 2);
    LS_CHECK(!ls_tshare_mc_frame(t, 7, &from, &id, &type));
    LS_CHECK(!ls_tshare_mc_frame(t, 5, &from, &id, &type));
    LS_CHECK(!ls_tshare_mc_frame(t, 1, &from, &id, &type));
}

LS_CASE(the_log_counts_each_frame_once_per_sender)
{
    static ls_tshare_log_t l;
    memset(&l, 0, sizeof(l));
    ls_tshare_rec_t r;
    memset(&r, 0, sizeof(r));
    r.net = LS_TSHARE_MT; r.from = 0x1234; r.id = 1;
    LS_CHECK(ls_tshare_log_add(&l, &r));
    LS_CHECK(!ls_tshare_log_add(&l, &r));
    r.id = 2;
    LS_CHECK(ls_tshare_log_add(&l, &r));
    r.net = LS_TSHARE_MC; r.from = 0x1234; r.id = 2;
    LS_CHECK(ls_tshare_log_add(&l, &r));
    LS_EQ_INT(l.uniq[LS_TSHARE_MT], 2);
    LS_EQ_INT(l.dup[LS_TSHARE_MT], 1);
    LS_EQ_INT(l.uniq[LS_TSHARE_MC], 1);
    LS_EQ_INT(l.who[0].uniq, 2);
    LS_EQ_INT(l.who[0].dup, 1);
    LS_EQ_INT(l.who[1].net, LS_TSHARE_MC);
    LS_EQ_INT(l.who[0].last, 2);
    r.net = LS_TSHARE_MT; r.from = 0x1234; r.id = 2;
    LS_CHECK(!ls_tshare_log_add(&l, &r));
    LS_EQ_INT(l.dup[LS_TSHARE_MT], 2);
    for (uint32_t i = 0; i < 200; i++) {
        r.net = LS_TSHARE_MT; r.from = 100 + i % 12; r.id = i;
        LS_CHECK(ls_tshare_log_add(&l, &r));
    }
    LS_EQ_INT(l.who[LS_TSHARE_SENDERS - 1].from, 105);
    LS_EQ_INT(l.uniq[LS_TSHARE_MT], 202);
    r.net = 2;
    LS_CHECK(!ls_tshare_log_add(&l, &r));
    LS_CHECK(!ls_tshare_log_add(NULL, &r));
}

LS_CASE(moving_the_slot_by_hand_keeps_the_counters)
{
    ls_tshare_t s = fresh(LS_TSHARE_ON);
    s.st[LS_TSHARE_MC].frames = 5;
    LS_EQ_INT(ls_tshare_step(&s, 100, LS_LORA_PREAMBLE), LS_TSHARE_STAY);
    ls_tshare_at(&s, LS_TSHARE_MT, 500);
    LS_CHECK(!ls_tshare_holding(&s));
    LS_EQ_INT(s.slot, LS_TSHARE_MT);
    LS_EQ_INT(s.st[LS_TSHARE_MC].frames, 5);
    LS_EQ_INT(s.st[LS_TSHARE_MC].on_us, 500);
    ls_tshare_at(&s, 9, 600);
    LS_EQ_INT(s.slot, LS_TSHARE_MC);
}

typedef struct { int64_t at, pre_end, end; uint8_t net; bool got; } sim_pkt_t;

static int64_t on_since;
static int on_slot;
static uint32_t rng_state;

static uint32_t rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static int sim_flags(const sim_pkt_t *p, int n, int64_t now, const ls_tshare_t *s, int *which)
{
    const ls_lora_cfg_t mc = mc_cfg(), mt = mt_cfg();
    *which = -1;
    for (int i = 0; i < n; i++) {
        if (p[i].net != s->slot || p[i].got) continue;
        const uint32_t ts = ls_tshare_symbol_us(p[i].net == LS_TSHARE_MC ? &mc : &mt);
        const int64_t start = p[i].at > on_since ? p[i].at : on_since;
        const int64_t detect = start + (int64_t)t_detect * ts;
        if (detect > p[i].pre_end || now < detect) continue;
        *which = i;
        if (now >= p[i].end) return LS_LORA_END;
        return now >= p[i].pre_end + 12 * (int64_t)ts ? LS_LORA_PREAMBLE | LS_LORA_HEADER : LS_LORA_PREAMBLE;
    }
    return 0;
}

static void simulate(uint8_t mode, int packets, int *got_mc, int *got_mt, int *sent_mc, int *sent_mt)
{
    const ls_lora_cfg_t mc = mc_cfg(), mt = mt_cfg();
    sim_pkt_t *p = calloc((size_t)packets, sizeof(*p));
    rng_state = 0x2545F491u;
    int64_t t = 50000;
    *sent_mc = *sent_mt = *got_mc = *got_mt = 0;
    for (int i = 0; i < packets; i++) {
        p[i].net = (uint8_t)(rnd() & 1);
        const ls_lora_cfg_t *c = p[i].net == LS_TSHARE_MC ? &mc : &mt;
        const int len = 20 + (int)(rnd() % 120u);
        p[i].at = t + (int64_t)(rnd() % 700000u);
        p[i].pre_end = p[i].at + (int64_t)c->preamble * ls_tshare_symbol_us(c);
        p[i].end = p[i].at + ls_tshare_toa_us(c, len);
        t = p[i].end + 20000;
        if (p[i].net == LS_TSHARE_MC) (*sent_mc)++; else (*sent_mt)++;
    }
    ls_tshare_t s = fresh(mode);
    on_since = 0;
    on_slot = s.slot;
    for (int64_t now = 0; now < t + 1000000; now += 1000) {
        int which;
        const int flags = sim_flags(p, packets, now, &s, &which);
        const ls_tshare_act_t a = ls_tshare_step(&s, now, flags);
        if (a == LS_TSHARE_FETCH) {
            if (which >= 0) {
                p[which].got = true;
                if (p[which].net == LS_TSHARE_MC) (*got_mc)++; else (*got_mt)++;
            }
            ls_tshare_got(&s, which >= 0 ? 1 : 0);
        } else if (a == LS_TSHARE_HOP) {
            ls_tshare_hopped(&s, now + LS_TSHARE_HOP_US, true);
            on_since = now + LS_TSHARE_HOP_US;
            on_slot = s.slot;
        }
    }
    free(p);
}

LS_CASE(the_model_capture_matches_the_plan_for_each_detect_length)
{
    int got_mc, got_mt, sent_mc, sent_mt;
    for (uint8_t d = 3; d <= 7; d++) {
        t_detect = d;
        ls_tshare_t s = fresh(LS_TSHARE_ON);
        simulate(LS_TSHARE_ON, 400, &got_mc, &got_mt, &sent_mc, &sent_mt);
        LS_CHECK(sent_mc > 150 && sent_mt > 150);
        LS_CHECK(abs(got_mc * 1000 / sent_mc - (int)s.plan.expect_pm[LS_TSHARE_MC]) <= 60);
        LS_CHECK(abs(got_mt * 1000 / sent_mt - (int)s.plan.expect_pm[LS_TSHARE_MT]) <= 60);
        if (d <= 4) LS_CHECK(got_mc == sent_mc && got_mt == sent_mt);
    }
    t_detect = LS_TSHARE_DETECT_SYMS;
    simulate(LS_TSHARE_PIN_MT, 400, &got_mc, &got_mt, &sent_mc, &sent_mt);
    LS_EQ_INT(got_mc, 0);
    LS_EQ_INT(got_mt, sent_mt);
    simulate(LS_TSHARE_PIN_MC, 400, &got_mc, &got_mt, &sent_mc, &sent_mt);
    LS_EQ_INT(got_mc, sent_mc);
    LS_EQ_INT(got_mt, 0);
}
