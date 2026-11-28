/* Synthetic FFT frames, reduced and displayed locally. No receiver lease. */
#define LAP_TARGET_API_21
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <math.h>
#include <stdio.h>

enum { BINS = 128, FRAMES = 10, ROW_MS = 50 };
static const lap_wf_line_t scale = {.floor_db = -82.0f, .top_db = -38.0f};
static float power[85], sum[BINS], output[2 * BINS];
static unsigned char peak[BINS];
static uint32_t origin, previous, accepted, skipped;
static bool started;
static int check_mean[4], check_peak[4];

/* The same pulse moves across each group of 32 bins, leaving a trace.
   Codes express dBFS + 84. Groups use 1, 3, 10 and 0 high frames. */
static void reduce_row(uint32_t slot)
{
    const unsigned position = 3 + slot % 26;
    const unsigned phase = slot % FRAMES;
    const unsigned durations[] = {1,3,10,0};
    for (unsigned bin = 0; bin < BINS; bin++) {
        sum[bin] = 0;
        peak[bin] = 0;
    }
    for (unsigned frame = 0; frame < FRAMES; frame++) {
        unsigned t = (frame + FRAMES - phase) % FRAMES;
        for (unsigned bin = 0; bin < BINS; bin++) {
            unsigned group = bin / 32, x = bin % 32;
            /* The fourth group has a fixed control and a second control
               that rises from -80 to -65 dBFS for one frame each row. */
            unsigned code = 4;
            if (group == 3 && x == 1 && t == 0) code = 19;
            if (x >= position && x <= position+1 && t < durations[group]) code = 44;
            sum[bin] += power[code];
            if (code > peak[bin]) peak[bin] = (unsigned char)code;
        }
    }
    for (unsigned bin = 0; bin < BINS; bin++) {
        output[bin] = (10.0f / 2.302585093f) * logf(sum[bin] / FRAMES);
        output[BINS+bin] = (int)peak[bin] - 84;
    }
    for (unsigned i = 0; i < 4; i++) {
        unsigned bin = i*32 + position;
        check_mean[i] = (int)(output[bin]*10.0f - 0.5f);
        check_peak[i] = (int)(output[BINS+bin]*10.0f - 0.5f);
    }
}

static void enter(void)
{
    for (int code = 0; code < 85; code++)
        power[code] = powf(10.0f, (code-84) / 10.0f);
    origin = lap_millis();
    started = false;
    accepted = skipped = 0;
}

static bool key(lap_key_t k, char ch)
{
    if (k != LAP_KEY_CHAR || ch != 's' || !started) return false;
    lap_log("burst ms=%lu row=%lu accepted=%lu skipped=%lu",
            (unsigned long)(lap_millis()-origin), (unsigned long)previous,
            (unsigned long)accepted, (unsigned long)skipped);
    lap_log("tenths mean=%d,%d,%d,%d peak=%d,%d,%d,%d control=%d,%d",
            check_mean[0],check_mean[1],check_mean[2],check_mean[3],
            check_peak[0],check_peak[1],check_peak[2],check_peak[3],
            (int)(10*output[97]-0.5f),(int)(10*output[97+BINS]-0.5f));
    return true;
}

static void draw(void)
{
    const uint32_t slot = (lap_millis()-origin) / ROW_MS;
    if (!started || slot != previous) {
        reduce_row(slot);
        if (lap_wf_push(output, 2*BINS, &scale)) {
            skipped += started ? slot - previous - 1 : slot;
            previous = slot;
            started = true;
            accepted++;
        }
    }
    const uint8_t cyan = LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLACK);
    const uint8_t ink = LAP_ATTR(LAP_WHITE, LAP_BLACK);
    int width = lap_cols(), height = lap_rows();
    lap_clear(ink);
    lap_put_str(1,0,"FFT BURSTS / SYNTHETIC",cyan);
    lap_put_str(1,1,"10 frames per 50 ms row",ink);
    lap_put_str(1,3,"MEAN POWER",cyan);
    lap_put_str(width/2,3,"PEAK POWER",cyan);
    lap_wf_draw(1,4,width-2,height-7,LAP_WF_MINI);
    lap_put_str(1,height-2,"Both halves: 5 / 15 / 50 ms / control",ink);
}
LAP_APP(.id="lr_fft_burst",.name="FFT burst bench",.sub="Mean and peak",.version="0.1",
        .author="LakeShark",.icon=LAP_ICON_TOWER,.color=LAP_CYAN,
        .enter=enter,.draw=draw,.key=key);
