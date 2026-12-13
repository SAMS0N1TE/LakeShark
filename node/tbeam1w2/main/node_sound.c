#include "node_sound.h"

/* RTTTL-style note/rest sequences in Hz and ms. No parsing or task needed
   while playing. WATCH cadence matches its three existing LED patterns. */
static const sound_note_t songs[SOUND_EVENTS][7] = {
    [SOUND_STOP]    = {{880, 40}},
    [SOUND_START]   = {{1320, 40}},
    [SOUND_METER]   = {{1319, 80}, {0, 40}, {1568, 100}},
    [SOUND_MESH]    = {{1760, 80}, {0, 60}, {1175, 100}},
    [SOUND_PAGER]   = {{1568, 80}, {1976, 80}, {2349, 140}},
    [SOUND_BATTERY] = {{988, 180}, {0, 100}, {784, 220}},
    [SOUND_FLOCK]   = {{2300, 180}},
    [SOUND_POLICE]  = {{2300, 80}, {0, 100}, {1976, 80}},
    [SOUND_TRACKER] = {{1976, 80}, {0, 80}, {2300, 80}, {0, 80}, {2637, 80}},
    [SOUND_TEST]    = {{2000, 240}, {0, 120}, {2300, 240}},
};

unsigned sound_duty(unsigned config)
{
    static const uint16_t duty[] = {0, 100, 250, 500};
    return duty[config & SOUND_VOLUME];
}

uint16_t sound_frame(sound_player_t *p, unsigned events, uint32_t now, bool *led)
{
    p->pending |= events & ((1u << SOUND_EVENTS) - 1);
    *led = false;
    if(p->playing) {
        const sound_note_t *n = songs[p->playing - 1];
        uint32_t at = now - p->started;
        for(; n->ms && at >= n->ms; n++) at -= n->ms;
        if(n->ms) {
            *led = p->playing >= SOUND_METER + 1 && p->playing <= SOUND_BATTERY + 1 && n->hz;
            return n->hz;
        }
        p->playing = 0;
    }
    if(!p->pending) return 0;
    unsigned event = 31u - (unsigned)__builtin_clz(p->pending);
    p->pending &= ~(1u << event);
    p->playing = (uint8_t)(event + 1);
    p->started = now;
    *led = event >= SOUND_METER && event <= SOUND_BATTERY;
    return songs[event][0].hz;
}

bool sound_battery_sample(sound_battery_t *battery, float volts)
{
    const bool one = volts >= 2.8f && volts <= 4.4f;
    const bool two = volts >= 5.5f && volts <= 8.6f;
    if(!one && !two) { *battery = (sound_battery_t){0}; return false; }
    const float threshold = two ? 6.6f : 3.3f;
    if(volts >= threshold) {
        battery->low_samples = 0;
        if(volts >= threshold + (two ? 0.4f : 0.2f)) battery->alerted = false;
    } else if(!battery->alerted && ++battery->low_samples >= 2) {
        battery->alerted = true;
        return true;
    }
    return false;
}
