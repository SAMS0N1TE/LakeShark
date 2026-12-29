/* The ADS-B app's replay calls for a simulator without its receive task: the
   real log reader and decoder, worked once a frame from the screen's own call. */
#include "adsb_app.h"
#include "adsb_state.h"
#include "adsb_decode.h"
#include "air_tape.h"
#include "esp_timer.h"
#include "event_bus.h"
#include "audio_events.h"
#include "plane_audio.h"

/* The decoder's ways out, for a program that has none. */
void event_bus_publish_contact(evt_kind_t kind, const char *app, const evt_contact_t *c) { (void)kind; (void)app; (void)c; }
void audio_events_publish(audio_evt_kind_t kind, uint32_t icao, const char *callsign, bool shaky) { (void)kind; (void)icao; (void)callsign; (void)shaky; }
plane_category_t plane_classify(uint32_t icao, const char *callsign) { (void)icao; (void)callsign; return PLANE_UNKNOWN; }

static bool s_want;
bool adsb_replay_start(const char *path)
{
    if (s_want || adsb_state_replay() || !air_replay_open(path, esp_timer_get_time())) return false;
    adsb_state_set_replay(true);
    adsb_decode_init();
    return s_want = true;
}
void adsb_replay_stop(void)
{
    s_want = false;
    air_replay_close();
    adsb_decode_init();
    adsb_state_set_replay(false);
}
bool adsb_replay_wanted(void)
{
    static air_frame_t f;
    if (s_want) for (int i = 0; i < 4096 && air_replay_next(esp_timer_get_time(), &f) > 0; i++) (void)air_replay_decode(&f);
    return s_want;
}
