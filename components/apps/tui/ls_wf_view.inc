/* Included by ls_wf_source.c: what each radio is asked to show, LIVE on one
   frequency or SWEEP from here to there (ls_wf_source_set_view). */

static bool pump_c6(void)
{
    if (!s_c6) return idle(LS_WF_IDLE_FAILED, "C6 view not loaded");
    if (!s_c6_on) {
        if (s_c6_failed) return idle(LS_WF_IDLE_FAILED, s_idle_c6);
        const view_t *v = view_of(LS_WF_SRC_C6);
        const char *why = NULL;
        /* 0 to 0 asks the module for its own first view. */
        if (!s_c6->start((ls_wf_view_t)v->view, v->lo[v->view], v->hi[v->view], &why)) {
            s_c6_failed = true;                 /* until it is chosen again */
            s_idle_c6 = why ? why : "The C6 did not start";
            return idle(LS_WF_IDLE_FAILED, s_idle_c6);
        }
        s_c6_on = true;
    }
    if (s_c6->pump()) return true;
    return idle(LS_WF_IDLE_WAITING, s_c6->reason && s_c6->reason() ? s_c6->reason() : "Waiting for the C6");
}

/* The sweep's ends and the live span this radio was left with, once a boot:
   from then on the receiver holds them itself. */
static void fm_view_back(void)
{
    static bool done;
    if (done) return;
    done = true;
    const view_t *v = view_of(LS_WF_SRC_FM);
    if (v->hi[LS_WF_VIEW_SWEEP]) {
        FM.scan_start_hz = v->lo[LS_WF_VIEW_SWEEP];
        FM.scan_stop_hz = v->hi[LS_WF_VIEW_SWEEP];
    }
    const uint32_t span = v->hi[LS_WF_VIEW_LIVE] - v->lo[LS_WF_VIEW_LIVE];
    if (span) for (s_fm_base = 1; s_fm_base < FM_SPECTRUM_ZOOM_MAX && s_fm_native / (s_fm_base * 2) >= span; s_fm_base *= 2) { }
    s_wide.live = wide_can() && span > FM_OWN_MAX_HZ;
    if (v->set && v->view == LS_WF_VIEW_SWEEP && FM.mode != FM_MODE_SCAN) ls_wf_fm_sweep(true);
}

static ls_wf_src_t real_src(ls_wf_src_t src)
{
    return src == LS_WF_SRC_AUTO ? ls_wf_source_get() : src;
}
/* Whether the source's I/Q comes from the LoRa chip. */
static bool on_lora_chip(ls_wf_src_t src)
{
    return src == LS_WF_SRC_LORA || (src == LS_WF_SRC_FM && app_uses_lr(LS_RSEL_FM)) ||
           (src == LS_WF_SRC_P25 && app_uses_lr(LS_RSEL_P25));
}

LS_COLD int ls_wf_source_limits(ls_wf_src_t src, uint32_t (*lohi)[2], int max)
{
    uint32_t r[2][2];
    int n = 0;
    src = real_src(src);
    if (src == LS_WF_SRC_C6) return s_c6 && s_c6->limits ? s_c6->limits(lohi, max) : 0;
    if (src == LS_WF_SRC_AUTO) return 0;
    if (on_lora_chip(src)) {
        const uint32_t caps = wf_caps();
        r[n][0] = ls_lora_rx_min_hz(caps);
        r[n++][1] = ls_lora_rx_lf_max_hz(caps);
        if ((caps & LS_LORA_CAP_RX_WIDE) && (caps & LS_LORA_CAP_BAND_1G5_2G5)) {
            r[n][0] = LS_LORA_RX_HF_MIN_HZ;
            r[n++][1] = ls_lora_rx_hf_max_hz(caps);
        }
    } else {
        r[n][0] = src == LS_WF_SRC_P25 ? 24000000u : LS_HF_MIN_HZ;
        r[n++][1] = 1766000000u;
    }
    if (n > max) n = max;
    for (int i = 0; i < n; i++) { lohi[i][0] = r[i][0]; lohi[i][1] = r[i][1]; }
    return n;
}

/* Inside one stretch, or why not. */
static bool within(ls_wf_src_t src, uint32_t lo, uint32_t hi, const char **why)
{
    uint32_t r[4][2];
    const int n = ls_wf_source_limits(src, r, 4);
    if (!n) { *why = "This radio has no range to tune"; return false; }
    if (lo < r[0][0]) { *why = "Below what this radio tunes"; return false; }
    if (hi > r[n - 1][1]) { *why = "Above what this radio tunes"; return false; }
    for (int i = 0; i < n; i++) if (lo >= r[i][0] && hi <= r[i][1]) return true;
    *why = "Crosses the gap between its two inputs";
    return false;
}

LS_COLD int ls_wf_source_live_spans(ls_wf_src_t src, uint32_t *hz, int max)
{
    int n = 0;
    src = real_src(src);
    if (src == LS_WF_SRC_C6) return s_c6 && s_c6->spans ? s_c6->spans(hz, max) : 0;
    if (src == LS_WF_SRC_LORA && ls_wf_source_w16()) return 0;
    if (src == LS_WF_SRC_LORA) {
        static const uint32_t wide[] = { 5000000, 2000000, 1000000, 500000, 250000 };
        for (int i = 0; lr_live_has(250000) && i < 5 && n < max; i++) hz[n++] = wide[i];
        if (n < max) hz[n++] = 125000;
    } else if (src == LS_WF_SRC_FM && !app_uses_lr(LS_RSEL_FM)) {
        static const uint32_t wide_ones[] = { 2400000, 2000000, 1000000 };
        for (int i = 0; wide_can() && i < 3 && n < max; i++) hz[n++] = wide_ones[i];
        for (unsigned f = 1; f <= FM_SPECTRUM_ZOOM_MAX && n < max; f *= 2) hz[n++] = s_fm_native / f;
    } else if (src == LS_WF_SRC_FM || src == LS_WF_SRC_P25) {
        if (n < max) hz[n++] = on_lora_chip(src) ? 125000 : s_live_owner == LS_WF_OWNER_P25 && s_live_span ? s_live_span : 240000;
    }
    return n;
}

/* The span this source has nearest to the one asked for. */
static uint32_t near_span(ls_wf_src_t src, uint32_t want)
{
    uint32_t s[12], best = 0;
    const int n = ls_wf_source_live_spans(src, s, 12);
    for (int i = 0; i < n; i++) {
        const uint64_t now = best > want ? (uint64_t)best * 1000 / want : (uint64_t)want * 1000 / (best ? best : 1);
        const uint64_t next = s[i] > want ? (uint64_t)s[i] * 1000 / want : (uint64_t)want * 1000 / s[i];
        if (!best || next < now) best = s[i];
    }
    return best;
}

/* FM's picture starts over: another span or another way of measuring. */
static void fm_restart(void)
{
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    s_fm_seq_have = false;
}

static bool fm_view(ls_wf_view_t view, uint32_t lo, uint32_t hi, const char **why)
{
    if (wide_can() && (view == LS_WF_VIEW_SWEEP || hi - lo > FM_OWN_MAX_HZ)) {
        s_wide.sweep = view == LS_WF_VIEW_SWEEP;
        if (s_wide.sweep) { FM.scan_start_hz = lo; FM.scan_stop_hz = hi; }
        else {
            s_wide.live = s_wide.parted = true;
            if (FM.mode == FM_MODE_SCAN) lakeshark_fm_set_mode(s_fm_live_mode);
        }
        s_lr_zoom = 1;
        ls_wf_zoom_drop();
        fm_restart();
        return true;
    }
    if (view == LS_WF_VIEW_SWEEP) {
        FM.scan_start_hz = lo;
        FM.scan_stop_hz = hi;
        if (FM.mode == FM_MODE_SCAN) { lakeshark_fm_scan_restart(); fm_restart(); return true; }
        /* A locked receiver's sweep would centre itself on the lock. */
        const bool locked = lakeshark_fm_frequency_locked();
        if (locked) lakeshark_fm_frequency_lock(false);
        ls_wf_fm_sweep(true);
        if (locked) lakeshark_fm_frequency_lock(true);
        return true;
    }
    const uint32_t hz = lo + (hi - lo) / 2;
    if (FM.mode == FM_MODE_SCAN) ls_wf_fm_sweep(false);
    if (hz != FM.freq_hz) {
        /* A tap on the picture moves a locked receiver, parked or not. */
        const bool locked = s_wide.on && lakeshark_fm_frequency_locked();
        if (locked) lakeshark_fm_frequency_lock(false);
        const bool ok = fm_running() || FM.lr_iq_active ? fm_marker(hz) : lakeshark_fm_set_freq(hz);
        if (locked) lakeshark_fm_frequency_lock(true);
        if (!ok) { *why = "The receiver refused that frequency"; return false; }
    }
    ls_wf_source_listen();
    if (!app_uses_lr(LS_RSEL_FM)) {
        s_fm_base = s_fm_native / (hi - lo);
        if (s_fm_base < 1) s_fm_base = 1;
        ls_wf_zoom_drop();
        (void)fm_spectrum_zoom(s_fm_base, 0);
    }
    return true;
}

bool ls_wf_source_set_view(ls_wf_src_t src, ls_wf_view_t view, uint32_t lo, uint32_t hi, const char **why)
{
    const char *unused;
    if (!why) why = &unused;
    *why = NULL;
    src = real_src(src);
    if (src == LS_WF_SRC_AUTO) { *why = "No receiver is running"; return false; }
    if (src == LS_WF_SRC_C6 && !s_c6) { *why = "C6 view not loaded"; return false; }
    if (hi <= lo) { *why = "The end is not above the start"; return false; }

    if (src == LS_WF_SRC_C6) {
        const char *no = NULL;
        if (!s_c6->start(view, lo, hi, &no)) { *why = no ? no : "The C6 cannot show that"; return false; }
        s_c6_on = true; s_c6_failed = false;
        if (s_c6->view_get) s_c6->view_get(&view, &lo, &hi);
        view_keep(src, view, lo, hi);
        return true;
    }
    const bool w16 = src == LS_WF_SRC_LORA && ls_wf_source_w16();
    if (view == LS_WF_VIEW_LIVE) {
        const uint32_t hz = lo + (hi - lo) / 2, span = near_span(src, hi - lo);
        if (w16 || !span) { *why = "This radio only sweeps"; return false; }
        if (!within(src, hz, hz, why)) return false;
        lo = hz > span / 2 ? hz - span / 2 : 0;
        hi = lo + span;
    } else {
        if (src == LS_WF_SRC_P25) { *why = "P25 listens to one channel at a time"; return false; }
        if (w16 && hi - lo > W16_SPEC_MAX_HZ) { *why = "The W16 sweeps 200 MHz at most"; return false; }
        if (!w16 && !within(src, lo, hi, why)) return false;
        if (hi - lo < 100000) { *why = "Under 100 kHz: use LIVE"; return false; }
    }

    if (src == LS_WF_SRC_FM) {
        if (!fm_view(view, lo, hi, why)) return false;
    } else if (src == LS_WF_SRC_P25) {
        const uint32_t hz = lo + (hi - lo) / 2;
        if (hz != s_tune_freq_hz) { scan_engine_stop(); lakeshark_p25_set_freq(hz); }
    } else {
        s_view_hz = 0; s_app_view = false; s_panned = false;
        s_scan_why = NULL;
        s_lr_zoom = 1;
        ls_wf_zoom_drop();
        if (view == LS_WF_VIEW_SWEEP) {
            if (s_lora_min_hz != lo || s_lora_max_hz != hi) {
                s_lora_window_seeded = false;
                ls_wf_claim(LS_WF_OWNER_NONE, NULL);
            }
            s_lora_band_set = true;
            s_lora_min_hz = lo; s_lora_max_hz = hi;
        }
        if (w16) return true;
    }
    view_keep(src, view, lo, hi);
    return true;
}

void ls_wf_source_remembered(ls_wf_src_t src, ls_wf_view_t view, uint32_t *lo, uint32_t *hi)
{
    src = real_src(src);
    const view_t *v = view_of(src);
    *lo = v->lo[view]; *hi = v->hi[view];
    if (src == LS_WF_SRC_FM) {
        if (view == LS_WF_VIEW_SWEEP) { *lo = FM.scan_start_hz; *hi = FM.scan_stop_hz; return; }
        if (s_wide.live && wide_can() && *hi - *lo > FM_OWN_MAX_HZ) return;
        const uint32_t span = app_uses_lr(LS_RSEL_FM) ? 125000 : s_fm_native / s_fm_base;
        *lo = FM.freq_hz > span / 2 ? FM.freq_hz - span / 2 : 0;
        *hi = *lo + span;
    } else if (src == LS_WF_SRC_P25 && view == LS_WF_VIEW_LIVE) {
        const uint32_t span = near_span(src, 240000);
        *lo = s_tune_freq_hz > span / 2 ? s_tune_freq_hz - span / 2 : 0;
        *hi = *lo + span;
    } else if (src == LS_WF_SRC_LORA) {
        if (view == LS_WF_VIEW_SWEEP) { *lo = s_lora_band_set || !*hi ? s_lora_min_hz : *lo; *hi = s_lora_band_set || !*hi ? s_lora_max_hz : *hi; return; }
        /* A width kept by another radio or an older build becomes the nearest
           one this chip has: the picture is drawn at that, whatever was kept. */
        const uint32_t want = *hi ? *hi - *lo : 250000, has = near_span(src, want), span = has ? has : want;
        const ls_lora_cfg_t *cfg = ls_lora_cfg();
        const uint32_t hz = s_view_hz ? s_view_hz : *hi ? *lo + want / 2 : cfg ? cfg->freq_hz : s_channel_hz ? s_channel_hz : 915000000u;
        *lo = hz - span / 2; *hi = *lo + span;
    }
}

void ls_wf_source_get_view(ls_wf_src_t src, ls_wf_view_t *view, uint32_t *lo_hz, uint32_t *hi_hz)
{
    ls_wf_view_t at;
    uint32_t lo = 0, hi = 0;
    src = real_src(src);
    const view_t *v = view_of(src);
    at = (ls_wf_view_t)v->view;
    if (src == LS_WF_SRC_FM) at = wide_sweeps() ? LS_WF_VIEW_SWEEP : LS_WF_VIEW_LIVE;
    else if (src == LS_WF_SRC_P25) at = LS_WF_VIEW_LIVE;
    else if (src == LS_WF_SRC_LORA && s_view_hz) at = LS_WF_VIEW_LIVE;
    else if (src == LS_WF_SRC_LORA && ls_wf_source_w16()) at = LS_WF_VIEW_SWEEP;
    else if (src == LS_WF_SRC_LORA && !v->set) at = ls_lora_cfg() || s_channel_hz ? LS_WF_VIEW_LIVE : LS_WF_VIEW_SWEEP;
    if (src == LS_WF_SRC_C6 && s_c6 && s_c6->view_get && s_c6_on) s_c6->view_get(&at, &lo, &hi);
    else if (src != LS_WF_SRC_AUTO) ls_wf_source_remembered(src, at, &lo, &hi);
    if (view) *view = at;
    if (lo_hz) *lo_hz = lo;
    if (hi_hz) *hi_hz = hi;
}

bool ls_wf_source_detail(uint32_t *points, uint32_t *hz_per_point)
{
    if (s_c6_on && s_c6) return s_c6->detail && s_c6->detail(points, hz_per_point);
    if (points) *points = s_det_points;
    if (hz_per_point) *hz_per_point = s_det_hz;
    return s_det_points != 0;
}
