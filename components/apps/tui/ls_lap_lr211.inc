/* API 2.11: an LR2021's frequency correction and transmit grid in
 * lap_radio_info2_t, the transmit offset lap_tx_* applies, and the receive
 * route snapshot behind lap_rx_route. Included in the session owner
 * (ls_lap_radio.c) after ls_lap_rx24.inc, on board and bench alike. */

/* An LR2021 transmits this far above the crystal its own receiver measures
   (against an LTE-referenced HackRF: T-Display +0.065 ppm, Nano radio
   B +0.044). The board's FT8 sender adds the same (lr2021_ft8tx.inc,
   LR_TXOFF_PPM), and only once a correction is set: without one the
   crystal's own error is far larger than this. */
#define LR211_TXOFF_PPB 55
/* The transmit grid: the synthesizer word is Hz x 2^20 / 1e6 and transmit
   ignores its low 7 bits (ls_lora_lr20xx.h, LR20XX_TX_GRID_HZ). */
#define LR211_TX_STEP_HZ (1e6f / 8192.0f)
/* A T-Display's crystal read -0.29 ppm 1-2 min after boot and
   settled at -0.25 within about 5 min (lr2021_cell.inc warns the same). */
#define LR211_WARM_US (300LL * 1000000LL)

/* Version 1 (API 2.4..2.10) is the 504-byte prefix; 2.11 appends 16 bytes. */
#define LR211_INFO2_V1 offsetof(lap_radio_info2_t, rx_ppb)
_Static_assert(offsetof(lap_radio_info2_t, rx_ppb) == 504 && sizeof(lap_radio_info2_t) == 520,
               "lap_radio_info2_t: version 1 prefix and version 2 size");
_Static_assert(sizeof(lap_rx_route_t) == 32, "lap_rx_route_t ABI");

static int32_t lr211_tx_offset(int32_t rx_ppb) { return rx_ppb ? LR211_TXOFF_PPB : 0; }

void ls_lap_lr_freq_fill(lap_radio_info2_t *o, int32_t rx_ppb, int64_t up_us) {
    o->rx_ppb = rx_ppb;
    o->tx_offset_ppb = lr211_tx_offset(rx_ppb);
    o->tx_step_hz = LR211_TX_STEP_HZ;
    o->correction = rx_ppb ? LAP_CORR_SAVED : LAP_CORR_NONE;
    o->freq_flags = LAP_FREQ_TX_GRID | LAP_FREQ_TX_IQ_EXACT |
                    (up_us >= 0 && up_us < LR211_WARM_US ? LAP_FREQ_WARMING : 0);
    o->reserved2 = 0;
}

/* As lrft8 asks: f / (1 + txoff 1e-6), rounded to a hertz. */
uint64_t ls_lap_lr_tx_hz(uint64_t hz, int32_t rx_ppb) {
    const int32_t off = lr211_tx_offset(rx_ppb);
    return off ? (uint64_t)llround((double)hz / (1.0 + (double)off * 1e-9)) : hz;
}

/* The route, written by the worker each pass and copied out by lap_rx_route. */
static LS_LAP_POOL struct {
    int rc;
    lap_rx_route_t route;
} p4_route_slots[LS_LAP_CONTEXTS];
#define p4_route (p4_route_slots[ls_lap_context_index()])

static void lr211_route_reset(void) {
    lk();
    p4_route.rc = LAP_RX_EAGAIN;
    memset(&p4_route.route, 0, sizeof(p4_route.route));
    ulk();
}
static void lr211_route_work(int radio) {
    lap_rx_route_t r;
    memset(&r, 0, sizeof(r));
    int rc = radio >= 0 && be() && be()->route ? be()->route(&r) : LAP_RX_EUNSUPPORTED;
    if (rc > 0) rc = 0;
    r.size = sizeof(r);
    r.version = 1;
    lk();
    p4_route.rc = rc;
    if (!rc) p4_route.route = r;
    ulk();
}

int lap_rx_route(int h, lap_rx_route_t *out, size_t size) {
    const int st = check(h);
    if (st < 0) return st;
    if (!rx24_output(out, size, sizeof(*out))) return LAP_RX_EINVAL;
    if (st != ST_RUNNING) return LAP_RX_EAGAIN;
    lk();
    const int rc = p4_route.rc;
    if (!rc) *out = p4_route.route;
    ulk();
    return rc;
}
