/* Test fixture for the dual-radio headless scenario. */
#include "lakeshark_app.h"

static int rx, tx, stage;
static uint8_t word[2] = {0xA5, 0xC3};
static int8_t iq[8000];

static void enter(void) {
    lap_radio_info_t radios[2];
    if (lap_radio_list(radios, 2) != 2 || !(radios[0].features & LAP_RXF_BURST)) {
        lap_log("burst212 fixture: dual radios missing");
        return;
    }
    lap_burst_config_t c = { .size = sizeof(c), .version = 1, .center_hz = 915000000,
        .rate_hz = 250000, .flags = LAP_BURST_ONLY_TX, .hang_ms = 2 };
    rx = lap_burst_start(0, &c);
}

static int send_bits(void) {
    lap_bits_config_t c = { .size = sizeof(c), .version = 1, .frequency_hz = 915000000,
        .bitrate = 1000, .deviation_hz = 5000, .modulation = LAP_BITS_FSK, .nbits = 16 };
    return lap_tx_bits(1, &c, word);
}

static bool key(lap_key_t ev, char ch) {
    if (ev != LAP_KEY_CHAR || ch != 't')
        return false;
    lap_burst_status_t s;
    if (lap_burst_status(rx, &s) || s.state != LAP_BURST_LISTENING || s.ignored != 1)
        lap_log("burst212 fixture: listener not armed");
    else
        tx = send_bits();
    return true;
}

static void draw(void) {
    if (tx <= 0 || stage == 3)
        return;
    lap_io_status_t s;
    if (lap_tx_status(tx, &s) || s.state != LAP_IO_DONE)
        return;
    lap_burst_meta_t m;
    if (lap_burst_next(rx, &m) != 1)
        return;
    if (m.tx != tx || m.flags != (LAP_BURST_SYNTHETIC | LAP_BURST_DURING_TX) ||
        lap_burst_read(rx, m.trigger_pair, iq, 4000) != 4000) {
        lap_log("burst212 fixture: invalid burst stage %d", stage);
        stage = 3;
        return;
    }
    unsigned decoded = 0;
    for (unsigned bit = 0; bit < 16; ++bit) {
        unsigned i = 2 * (bit * 250 + 125);
        int cross = iq[i] * iq[i + 3] - iq[i + 1] * iq[i + 2];
        decoded = decoded * 2 + (cross > 0);
    }
    lap_log("burst212 stage %d decoded %04x tx %d", stage, decoded, tx);
    ++stage;
    if (stage == 1) {
        word[1] ^= 0x3C;
        tx = send_bits();
    } else if (stage == 2) {
        for (unsigned n = 0; n < sizeof(iq); ++n)
            iq[n] /= 2;
        lap_packet_config_t c = { .size = sizeof(c), .version = 1, .frequency_hz = 915000000,
            .modulation = LAP_MOD_FSK, .bitrate = 1000, .deviation_hz = 5000,
            .bandwidth_hz = 192000, .sync_bits = 8 };
        tx = lap_tx_iq(1, &c, iq, 4000, 250000);
    }
}

LAP_APP(.id = "burst212_sim", .name = "BURST TEST", .version = "1.0",
        .flags = LAP_CAP_RADIO_RX | LAP_CAP_RADIO_TX, .enter = enter, .key = key, .draw = draw);
