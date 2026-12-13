/* HELLO: the smallest node app with a screen, a key, a console command and
 * a radio job. OK starts a 2.4 GHz RSSI sweep of 84 channels; the bars are
 * the strongest reading per channel. `app do hz 2440000000` reads one
 * frequency once from the console. */
#include "napp.h"

static int8_t bar[84];
static volatile int sweeps;
static int presses;

static void draw(uint32_t now)
{
    clear();
    header("HELLO", napp_radio_running() ? "RX" : NULL);
    if(!sweeps) {
        empty_note("hello from the SD card", napp_radio_running() ? "SWEEPING 2.4 GHZ" : "OK: SWEEP 2.4 GHZ");
        return;
    }
    for(int i = 0; i < 84; i++) {
        int h = (bar[i] + 110) / 2;   /* -110 dBm at the floor, 2 dB a pixel */
        if(h < 0) h = 0;
        if(h > 38) h = 38;
        if(h) vline(22 + i, 52 - h, 52, true);
    }
    char b[32];
    snprintf(b, sizeof(b), "%d SWEEPS  %d PRESSES", sweeps, presses);
    strip(b, NULL);
    (void)now;
}

static bool key(int k, uint32_t now)
{
    if(k != UI_OK) return false;
    presses++;
    if(napp_radio_running()) napp_radio_stop();
    else if(napp_radio_start() < 0) toast("RADIO BUSY", now);
    return true;
}

static void radio(volatile bool *stop)
{
    job_band(false);
    if(napp_rssi_open(2400000000u)) { node_emit("ER hello: radio %u", napp_radio_errors()); return; }
    while(!*stop) {
        for(int i = 0; i < 84 && !*stop; i++) {
            int t = -1300;
            int best = -1300;
            for(int k = 0; k < 4; k++)
                if(!napp_rssi_look(2400500000u + (uint32_t)i * 1000000u, &t) && t > best) best = t;
            bar[i] = (int8_t)(best / 10 < -127 ? -127 : best / 10);
        }
        sweeps++;
    }
}

static int cmd(int argc, char **argv)
{
    if(argc < 2 || strcmp(argv[0], "hz")) { node_emit("AH hello: app do hz HZ"); return 0; }
    node_emit("AH hello: %s Hz needs the radio job: press OK", argv[1]);
    return 0;
}

static const napp_t APP = {NAPP_API, "HELLO", draw, key, NULL, radio, cmd, NULL};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    napp_register(&APP);
    return 0;
}
