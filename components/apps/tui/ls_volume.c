/* The speaker's volume on the shared level control (ls_level.h). A file of its
   own, so that a page with a level and no sound need not link the audio. */
#include "ls_level.h"

#include <stdio.h>

#include "audio/audio_out.h"

void ls_volume_draw(ls_level_t *l, tui_surface *sf, tui_rect a, uint8_t hue)
{
    float f;
    const int ev = ls_level_follow(l, &f);
    if (ev == LS_SLIDER_MOVE) audio_volume_preview((int)(f * 100 + 0.5f));
    else if (ev == LS_SLIDER_DONE) audio_volume_set((int)(f * 100 + 0.5f));
    int v = audio_volume_get();
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    char t[20];
    /* What the amplifier is given, half a dB a step (audio_out.c). */
    if (audio_is_muted()) snprintf(t, sizeof(t), "%d%% MUTED", v);
    else if (v) snprintf(t, sizeof(t), a.w >= 32 ? "%d%% %.1f dB" : "%d%%", v, (double)((v - 100) * 0.5f));
    else snprintf(t, sizeof(t), "MUTED");
    ls_level_draw(l, sf, a, "VOLUME", t, v / 100.0f, hue, true);
}
void ls_volume_step(int direction)
{
    const int v = audio_volume_get();
    int to = direction > 0 ? (v / 5 + 1) * 5 : ((v + 4) / 5 - 1) * 5;
    to = to < 0 ? 0 : to > 100 ? 100 : to;
    if (to != v) audio_volume_set(to);
}
void ls_volume_leave(ls_level_t *l)
{
    if (ls_slider_drag_drop(&l->drag)) audio_volume_set(audio_volume_get());
    ls_level_hide(l);
    l->was = l->bar;
}
bool ls_volume_touch(ls_level_t *l, int col, int row)
{
    int step;
    float f;
    if (!ls_level_touch(l, col, row, &step, &f)) return false;
    if (step) ls_volume_step(step);
    else if (f >= 0) audio_volume_set((int)(f * 100 + 0.5f));
    return true;
}
