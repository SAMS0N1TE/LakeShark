#pragma once
#include <stdbool.h>

static inline int ls_hackrf_scale(int tenths)
{
    /* Twice the dB up to the RTL's 49.6, then the rest of the way to the
       top along a gentler slope: monotonic, every setting still reachable. */
    if (tenths <= 0) return 0;
    if (tenths <= 496) return tenths * 2;
    if (tenths >= 1130) return 1130;
    return 992 + (tenths - 496) * (1130 - 992) / (1130 - 496);
}

static inline int ls_hackrf_split(int amp_mode, int lna_fix, int vga_fix, int tenths_db, int *l, int *v, bool *a)
{
    /* The front end may pin the amp either way and fix a stage; the gain
       asked for is then spread over what is left free. All on "by gain",
       this is the split it always was. */
    bool amp = amp_mode == 2 || (amp_mode == 0 && tenths_db > 1020);
    int remaining = tenths_db - (amp ? 110 : 0);
    if (remaining < 0) remaining = 0;
    /* About half to the LNA (8 dB steps, at most 40) and the rest to the
       VGA (2 dB steps, at most 62). Filling the LNA first left 40 dB as
       LNA 40 + VGA 0, which starves the baseband and reads as a dead radio. */
    int lna = (remaining / 2 / 80) * 80;
    if (lna > 400) lna = 400;
    int vga = ((remaining - lna) / 20) * 20;
    if (vga > 620) {
        vga = 620;
        lna = ((remaining - vga) / 80) * 80;
        if (lna > 400) lna = 400;
    }
    if (lna_fix >= 0 && vga_fix >= 0) {
        lna = lna_fix * 10; vga = vga_fix * 10;
    } else if (lna_fix >= 0) {
        lna = lna_fix * 10;
        vga = remaining > lna ? ((remaining - lna) / 20) * 20 : 0;
        if (vga > 620) vga = 620;
    } else if (vga_fix >= 0) {
        vga = vga_fix * 10;
        lna = remaining > vga ? ((remaining - vga) / 80) * 80 : 0;
        if (lna > 400) lna = 400;
    }

    *l = lna; *v = vga; *a = amp;
    return lna + vga + (amp ? 110 : 0);
}

/* The app setting is on the historical slider scale. Enumerate the
   distinct answers after rounding and any fixed stages. */
static inline int ls_hackrf_steps(int amp_mode, int lna_fix, int vga_fix, int *settings, int max)
{
    int n = 0, previous = -1;
    for (int i = 0; i <= 1130 && n < max; i++) {
        int l, v;
        bool amp;
        int db = ls_hackrf_split(amp_mode, lna_fix, vga_fix, ls_hackrf_scale(i), &l, &v, &amp);
        if (db > previous) {
            settings[n++] = i;
            previous = db;
        }
    }
    return n;
}

static inline int ls_hackrf_auto_step(int previous, int peak, int *quiet)
{
    int next = previous;
    if (peak >= 90) next -= 60;
    if (peak >= 30) *quiet = 0;
    else if (++*quiet >= 3) { next += 20; *quiet = 0; }
    /* Keep the RF amp off in AUTO unless the user has pinned it on. */
    return next < 0 ? 0 : next > 1020 ? 1020 : next;
}
