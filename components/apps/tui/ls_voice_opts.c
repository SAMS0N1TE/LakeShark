/* See ls_voice_opts.h. A change that can be heard is heard at once,
   replacing any sample still playing. */
#include "ls_voice_opts.h"

#include <stdio.h>
#include <string.h>

#include "audio/audio_events.h"
#include "audio/audio_out.h"
#include "audio/speech.h"
#include "core/settings.h"
#include "ls_picker.h"
#include "ls_voice_tray.h"
#include "ls_textpack.h"

static void sample(const char *text)
{
    speech_cancel();
    if (audio_is_muted()) return;
    audio_out_ensure_unmuted();
    speech_say_async(text);
}

static const char *no_speech(const ls_opt_t *o)
{
    (void)o;
    return speech_available() ? NULL : "No speech in this build";
}

/* ---------------------------------------------------------------- voice -- */

/* Every voice in one list: the built-in ones first, then those on the card. */
#define CARD_MAX 12
static char s_card[CARD_MAX][SPEECH_VOICE_NAME_MAX];
static int s_cards;

static const char *voice_at(int i)
{
    return i < SPEECH_VOICE_COUNT ? speech_voice_name((speech_voice_t)i) : s_card[i - SPEECH_VOICE_COUNT];
}
/* heart-nano is shown as HEART NANO. */
static void shown(const char *id, char *out, size_t n)
{
    size_t i = 0;
    for (; id[i] && i + 1 < n; i++) out[i] = id[i] == '-' ? ' ' : id[i] >= 'a' && id[i] <= 'z' ? (char)(id[i] - 32) : id[i];
    out[i] = 0;
}
static bool card_voice(void)
{
    char used[SPEECH_VOICE_NAME_MAX];
    speech_voice_used(used, sizeof(used));
    return strcmp(used, speech_voice_name(speech_voice_get())) != 0;
}
static void tray_open(bool list);
static void settings_tray(void) { tray_open(false); }
static void voice_picked(int i)
{
    if (i < 0 || i >= SPEECH_VOICE_COUNT + s_cards) return;
    speech_cancel();
    speech_voice_use(voice_at(i));
}
static void to_options(void) { }            /* OPTIONS comes back by itself */
static void o_voice(const ls_opt_t *o)
{
    (void)o;
    char used[SPEECH_VOICE_NAME_MAX], name[SPEECH_VOICE_NAME_MAX];
    s_cards = speech_card_voices(s_card, CARD_MAX);
    speech_voice_used(used, sizeof(used));
    ls_picker_open("VOICE", voice_picked);
    ls_picker_back(to_options);
    int at = 0;
    for (int i = 0; i < SPEECH_VOICE_COUNT + s_cards; i++) {
        const bool now = !strcmp(used, voice_at(i));
        if (now) at = i;
        shown(voice_at(i), name, sizeof(name));
        ls_picker_add(name, now ? "IN USE" : i < SPEECH_VOICE_COUNT ? "BUILT IN" : "ON THE CARD");
    }
    ls_picker_select(at);
    if (!ls_tui_compact()) tray_open(true);
}
static void o_voice_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    char used[SPEECH_VOICE_NAME_MAX];
    speech_voice_used(used, sizeof(used));
    shown(used, out, n);
}

/* As before keeps every voice exactly as it was; clear says numbers, units,
   times and call signs as words. */
static const char *const READING[] = { "AS BEFORE", "CLEAR" };
static int o_reading(const ls_opt_t *o) { (void)o; return speech_clear_get(); }
static void o_set_reading(const ls_opt_t *o, int v)
{
    (void)o;
    speech_clear_set(v != 0);
    settings_speech_clear_set(v != 0);
    sample("154.430 MHz, 9:45 PM.");
}

/* A voice from the card has one way of reading, the clear one. */
static const char *no_reading(const ls_opt_t *o)
{
    const char *why = no_speech(o);
    return why ? why : card_voice() ? "ALWAYS CLEAR" : NULL;
}

static double o_level(const ls_opt_t *o) { (void)o; return speech_volume_get(); }
static void o_set_level(const ls_opt_t *o, double v)
{
    (void)o;
    const int pct = (int)(v + 0.5);
    speech_volume_set(pct);
    settings_speech_volume_set(pct);
    sample("LEVEL.");
}
static void o_level_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    snprintf(out, n, "%d%%", speech_volume_get());
}

/* The codec's volume, which everything the speaker plays goes through. */
static double o_speaker(const ls_opt_t *o) { (void)o; return audio_volume_get(); }
static void o_set_speaker(const ls_opt_t *o, double v) { (void)o; audio_volume_set((int)(v + 0.5)); }
static void o_speaker_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const int v = audio_volume_get();
    if (v > 0) snprintf(out, n, "%d%%", v);
    else snprintf(out, n, "OFF");
}

enum { TEST_ADSB, TEST_MESH, TEST_VOICE };
static void o_test(const ls_opt_t *o)
{
    switch (o->arg) {
    case TEST_ADSB:
        if (audio_is_muted()) break;
        audio_out_ensure_unmuted();
        audio_events_play_test();
        break;
    case TEST_MESH: sample(LS_TEXT(t_ls_voice_opts_message_from_lakeshark_mesh, "MESSAGE FROM LAKESHARK. MESH VOICE CHECK.")); break;
    default:        sample(VOICE_TRY_TEXT); break;
    }
}
static void o_test_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    snprintf(out, n, "%s", audio_is_muted() ? "MUTED" : "say it now");
}

#define ROW_VOICE                                                              \
    { .label = "VOICE", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .act = o_voice,                 \
      .show = o_voice_show, .why_not = no_speech }
#define ROW_READING                                                            \
    { .label = "READING", .kind = LS_OPT_CYCLE, .names = READING, .n = 2,             \
      .get = o_reading, .set = o_set_reading, .why_not = no_reading }
#define ROW_LEVEL                                                              \
    { .label = "VOICE LEVEL", .kind = LS_OPT_LEVEL, .num = o_level,            \
      .set_num = o_set_level, .lo = 0, .hi = 100, .step = 5,                   \
      .unit = "% of the speaker, 0 to 100", .show = o_level_show,              \
      .why_not = no_speech }
#define ROW_SPEAKER                                                            \
    { .label = "SPEAKER", .kind = LS_OPT_LEVEL, .num = o_speaker,              \
      .set_num = o_set_speaker, .lo = 0, .hi = 100, .step = 5,                 \
      .unit = "volume, 0 to 100", .show = o_speaker_show }
#define ROW_TEST(t)                                                            \
    { .label = (t) == TEST_VOICE ? "PLAY" : "TEST", .kind = LS_OPT_ACTION, .arg = (t), .act = o_test,       \
      .show = o_test_show, .why_not = no_speech }

/* ---------------------------------------------------------------- ADS-B -- */

static const char *const CALLOUT[] = { "OFF", "TONE", "SPOKEN" };
static int o_callout(const ls_opt_t *o) { return audio_event_mode_get((audio_evt_kind_t)o->arg); }
static void o_set_callout(const ls_opt_t *o, int v)
{
    audio_event_mode_set((audio_evt_kind_t)o->arg, (audio_mode_t)v);
}
#define ROW_CALLOUT(l, k)                                                      \
    { .label = (l), .kind = LS_OPT_CYCLE, .arg = (k), .names = CALLOUT,        \
      .n = AUD_MODE_COUNT, .get = o_callout, .set = o_set_callout }

/* ----------------------------------------------------------------- MESH -- */

static const char *const READ_OUT[] = { "OFF", "SENDER", "SENDER + TEXT" };
static int o_read_out(const ls_opt_t *o) { (void)o; return audio_events_mesh_say_get(); }
static void o_set_read_out(const ls_opt_t *o, int v) { (void)o; audio_events_mesh_say_set((audio_mesh_say_t)v); }

static const char *const WHICH[] = { "ALL", "DIRECT ONLY" };
static int o_which(const ls_opt_t *o) { (void)o; return audio_events_mesh_direct_only(); }
static void o_set_which(const ls_opt_t *o, int v) { (void)o; audio_events_mesh_set_direct_only(v != 0); }

#define ROW_READ_OUT                                                           \
    { .label = "READ OUT", .kind = LS_OPT_CYCLE, .names = READ_OUT,            \
      .n = AUD_MESH_COUNT, .get = o_read_out, .set = o_set_read_out,           \
      .why_not = no_speech }
#define ROW_WHICH                                                              \
    { .label = "MESSAGES", .kind = LS_OPT_CYCLE, .names = WHICH, .n = 2,              \
      .get = o_which, .set = o_set_which, .why_not = no_speech }

/* ---------------------------------------------------------------- lists -- */

static const ls_opt_t OPT_ADSB[] = {
    ROW_CALLOUT("NEW AIRCRAFT", AUDIO_EVT_NEW_CONTACT),
    ROW_CALLOUT("LOST AIRCRAFT", AUDIO_EVT_LOST_CONTACT),
    ROW_CALLOUT("POSITION", AUDIO_EVT_POSITION),
    ROW_VOICE, ROW_READING, ROW_LEVEL, ROW_SPEAKER, ROW_TEST(TEST_ADSB),
};
const ls_opt_ctx_t ls_voice_ctx_adsb = { .name = "VOICE", .job = -1,
                                         .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_ADSB) };

static const ls_opt_t OPT_MESH[] = {
    ROW_READ_OUT, ROW_WHICH,
    ROW_VOICE, ROW_READING, ROW_LEVEL, ROW_SPEAKER, ROW_TEST(TEST_MESH),
};
const ls_opt_ctx_t ls_voice_ctx_mesh = { .name = "VOICE", .job = -1,
                                         .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_MESH) };

static const ls_opt_t OPT_ADSB_CALLS[] = {
    ROW_CALLOUT("NEW AIRCRAFT", AUDIO_EVT_NEW_CONTACT),
    ROW_CALLOUT("LOST AIRCRAFT", AUDIO_EVT_LOST_CONTACT),
    ROW_CALLOUT("POSITION", AUDIO_EVT_POSITION),
    ROW_TEST(TEST_ADSB),
};
static const ls_opt_ctx_t CTX_ADSB_CALLS = { .name = "ADS-B", .job = -1,
                                             .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_ADSB_CALLS) };

static const ls_opt_t OPT_MESH_CALLS[] = { ROW_READ_OUT, ROW_WHICH, ROW_TEST(TEST_MESH) };
static const ls_opt_ctx_t CTX_MESH_CALLS = { .name = "MESH", .job = -1,
                                             .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_MESH_CALLS) };

static int alert_get(const ls_opt_t *o) { return speech_alert_enabled((speak_kind_t)o->arg); }
static void alert_set(const ls_opt_t *o, int v) { speech_alert_set((speak_kind_t)o->arg, v != 0); }
static const char *const SWITCH[] = { "OFF", "ON" };
#define ALERT(label_, kind_) { .label = label_, .arg = kind_, .kind = LS_OPT_TOGGLE, .names = SWITCH, \
                               .get = alert_get, .set = alert_set, .why_not = no_speech }
static const ls_opt_t ALERTS[] = {
    ALERT("GPS FIX", SPEAK_GPS),
    ALERT("TRACK RECORDING", SPEAK_TRACK),
    ALERT("LOW BATTERY", SPEAK_BATTERY),
    ALERT("WEATHER ALERTS", SPEAK_WEATHER),
    ALERT("APP ALERTS", SPEAK_APP),
};
static const ls_opt_ctx_t CTX_ALERTS = { .name = "SPOKEN ALERTS", .job = -1,
                                         .radio = LS_RSEL_NONE, LS_OPT_ROWS(ALERTS) };

static const ls_opt_t OPT_ALL[] = {
    ROW_VOICE, ROW_READING, ROW_LEVEL, ROW_SPEAKER, ROW_TEST(TEST_VOICE),
    { .label = "SPOKEN ALERTS", .kind = LS_OPT_MENU, .sub = &CTX_ALERTS },
    { .label = "ADS-B CALLOUTS", .kind = LS_OPT_MENU, .sub = &CTX_ADSB_CALLS },
    { .label = "MESH MESSAGES", .kind = LS_OPT_MENU, .sub = &CTX_MESH_CALLS },
};
const ls_opt_ctx_t ls_voice_ctx_all = { .name = "VOICE", .job = -1,
                                        .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_ALL) };

void ls_voice_settings(void) { ls_opt_open_tray(&ls_voice_ctx_all, settings_tray); }

static voice_tray_t tray;
static void tray_draw(tui_surface *sf, tui_rect area)
{
    if (!ls_voice_tray(&tray, sf, area, LS_TK_NONE, 0, -1, -1)) ls_picker_form(NULL);
}
static bool tray_key(ls_tk_t key, char ch)
{
    return ls_voice_tray(&tray, NULL, (tui_rect){0}, key, ch, -1, -1);
}
static bool tray_touch(int x, int y)
{
    return ls_voice_tray(&tray, NULL, (tui_rect){0}, LS_TK_NONE, 0, x, y);
}
static void tray_open(bool list)
{
    static const ls_picker_form_t form = { tray_draw, tray_key, tray_touch };
    tray = (voice_tray_t){ .list = list, .at = ls_picker_current(), .voice = voice_at,
                           .count = SPEECH_VOICE_COUNT + s_cards, .options = OPT_ALL, .sample = sample };
    if (list) {
        static const int key[] = { 0, 1, 3, 4 };
        tray.focus = key[tray.at % 4];
    }
    ls_picker_form(&form);
}
