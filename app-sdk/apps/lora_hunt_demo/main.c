#define LAP_TARGET_API_210
#include "lakeshark_app.h"
#include <stdio.h>

static int scan, error;
static unsigned packets;
static lap_lrscan_packet_t last;

static void enter(void) {
    const lap_lrscan_config_t config = {
        .size = sizeof(config), .version = 1, .count = 2, .sync_word = 0x12,
        .channels = {{.frequency_hz = 915000000, .bandwidth_hz = 125000, .sf = 7},
                     {.frequency_hz = 915250000, .bandwidth_hz = 62500, .sf = 8}}
    };
    packets = 0;
    int features = lap_radio_features();
    if (features < 0) scan = features;
    else if (features & LAP_RADIO_MULTI_SCAN) scan = lap_lrscan_start(&config);
    else scan = LAP_IO_ENOTSUP;
    error = scan < 0 ? scan : 0;
}

static void draw(void) {
    char text[64];
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    if (scan > 0 && !error) {
        for (unsigned i = 0; i < 8; ++i) {
            int n = lap_lrscan_next(scan, &last);
            if (n != 1) {
                error = n;
                break;
            }
            packets++;
        }
    }
    if (error == LAP_IO_ENOTSUP) snprintf(text, sizeof(text), "Multi-channel scan unavailable");
    else if (error) snprintf(text, sizeof(text), "Radio error %d", error);
    else if (packets) snprintf(text, sizeof(text), "%u packets  ch %u  %.1f dBm", packets,
                               (unsigned)last.channel, (double)last.rssi_dbm);
    else snprintf(text, sizeof(text), "Listening on 915.000 and 915.250 MHz");
    lap_put_str(1, 1, text, LAP_ATTR(LAP_GREEN, LAP_BLACK));
}

static void leave(void) {
    if (scan > 0) lap_lrscan_stop(scan);
}

LAP_APP(.id = "lora_hunt_demo", .name = "LORA HUNT", .sub = "two-channel LoRa receive",
        .version = "1.0", .author = "LakeShark", .icon = LAP_ICON_TOWER, .color = LAP_GREEN,
        .flags = LAP_CAP_RADIO_RX, .enter = enter, .draw = draw, .leave = leave);
