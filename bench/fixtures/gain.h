/* Share the same receiver step tables in the simulator and screen tests. */
#pragma once
#include <stdlib.h>
#include <string.h>
#include "ls_options.h"
#include "ls_rf_panel.h"
#include "radio/hackrf_gain.h"

int ls_gain_fixture(ls_gain_t *g)
{
    static const int rtl[] = {0,9,14,27,37,77,87,125,144,157,166,197,207,229,
                              254,280,297,328,338,364,372,386,402,421,434,439,445,480,496};
    if (g->radio == LS_RSEL_SDR_HACKRF) {
        int l, v;
        bool amp;
        g->count = ls_hackrf_steps(0,-1,-1,g->steps,64);
        g->applied = ls_hackrf_split(0,-1,-1,g->setting ? ls_hackrf_scale(g->setting) : 480,&l,&v,&amp);
        g->lna=l/10; g->vga=v/10; g->amp=amp;
    } else if (g->radio != LS_RSEL_LORA) {
        memcpy(g->steps,rtl,sizeof rtl);
        g->count = sizeof rtl / sizeof rtl[0];
        g->applied = rtl[0];
        for (int i=1; i<g->count; i++)
            if (abs(rtl[i]-g->setting)<abs(g->applied-g->setting)) g->applied=rtl[i];
    } else if (g->job != LS_RSEL_ADSB) g->applied = g->setting ? g->setting : 11;
    g->read_step = g->applied;
    if (g->radio == LS_RSEL_SDR_RTL && g->automatic) {
        const char *reported = getenv("LSSIM_RTL_AUTO_GAIN");
        g->applied = reported ? atoi(reported) : 0;
        g->read_step = reported ? g->applied : -1;
    }
    g->peak = getenv("LSSIM_CLIP") ? 100 : 42;
    g->noise = 8;
    if (getenv("LSSIM_GAIN_WEAK")) {
        g->read_step = -1;
        g->peak = 1;
        g->noise = 0;
        g->levelpm = 15;
        g->noisepm = 7;
        g->clips = 0;
        g->live = true;
        return 1;
    }
    g->levelpm = 10*g->peak;
    g->noisepm = 10*g->noise;
    g->clips = getenv("LSSIM_CLIP") ? 34 : 0;
    g->live = true;
    return 1;
}
