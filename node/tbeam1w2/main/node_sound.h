#pragma once
#include <stdbool.h>
#include <stdint.h>

enum sound_event {
    SOUND_STOP, SOUND_START, SOUND_METER, SOUND_MESH, SOUND_PAGER, SOUND_BATTERY,
    SOUND_FLOCK, SOUND_POLICE, SOUND_TRACKER, SOUND_TEST, SOUND_EVENTS
};
enum { SOUND_VOLUME = 3, SOUND_ACTIVE = 4, SOUND_CLICKS = 8, SOUND_DEFAULT = 3 };

typedef struct { uint16_t hz, ms; } sound_note_t;
typedef struct {
    unsigned pending;
    uint32_t started;
    uint8_t playing;  /* event + 1, zero when idle */
} sound_player_t;
typedef struct { uint8_t low_samples; bool alerted; } sound_battery_t;

uint16_t sound_frame(sound_player_t *player, unsigned events, uint32_t now, bool *led);
unsigned sound_duty(unsigned config);
bool sound_battery_sample(sound_battery_t *battery, float volts);
void hw_sound_event(enum sound_event event);
const char *hw_sound_test(void);  /* NULL on success, or a short OLED message */
#ifdef ESP_PLATFORM
int hw_buzzer_output(int pin, bool active, uint16_t hz, unsigned duty);
int hw_buzzer_pwm_signal(int pin);
void hw_sound_probe(const char *args);
void hw_sound_pause(bool pause);
#endif
