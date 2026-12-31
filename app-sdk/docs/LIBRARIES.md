# What the SDK's libraries do for an app

All of these are in [lib/](../lib) and end up inside your app, only the ones it uses. There is nothing
to install or link: write `#include "lap_quiet.h"` and call it. Each header begins with an example and
says what its answers are worth.

**API** is the oldest app API a library's own calls need, `-` when it makes none. A `.lap` asks for 2.6
at the least, so only a number above that keeps an app from older firmware. **Memory** is what you
keep for one of them on the board, as a `static` or from `malloc`. An app has 4 MB. `lsdk check` counts
all of this for your app.

`tests/test_libraries.py` reads this page: a library without a row, a wrong number and an example that
does not run are failures. `python app-sdk/tests/test_libraries.py --write` puts the numbers in.

## Listening

| Library | What it does | API | Memory |
|---|---|---|---|
| [lap_air_pairs](../lib/lap_air_pairs.h) | Check the first 16 bit pairs in an LR2021 1090 MHz reply | - | none |
| [lap_air_rx](../lib/lap_air_rx.h) | Read FANET, ADS-L and PFLAA aircraft reports | 2.14 | `lap_air_rx_t` 144 B |
| [lap_air_window](../lib/lap_air_window.h) | Count CRC-accepted frames and distinct aircraft in a [timed window](AIR_WINDOW.md) | - | `lap_air_window_t` 536 B |
| [lap_echo](../lib/lap_echo.h) | Estimate motion from Doppler shifts in one LTE channel ([usage](#lap_echo)) | - | `lap_echo_bytes()` 145 KB |
| [lap_c6_envelope](../lib/lap_c6_envelope.h) | Measure a burst envelope in a C6 sample buffer | - | caller's samples |
| [lap_c6_panel](../lib/lap_c6_panel.h) | Draw and operate the C6 burst controls | 2.24 | 65,520 bytes for samples |
| [lap_steer](../lib/lap_steer.h) | Use finger position to steer a ship and assist aiming | - | none |
| [lap_rate](../lib/lap_rate.h) | Select a supported sample rate across gaps in the radio's ranges | 2.4 | none |
| [lap_cell_csv](../lib/lap_cell_csv.h) | Format a cell record without coordinates ([example](CELLS.md#csv-rows-for-an-app-log)). The record type needs API 2.16. | - | none |
| [lap_lte](../lib/lap_lte.h) | Check repeated LTE sync and broadcast data in a CU8 recording ([build notes](#short-lte-recordings)) | - | 249236 bytes of workspace |
| [lap_meter](../lib/lap_meter.h) | Check [wireless M-Bus](METER_RX.md) frames and report metadata with optional address grouping and ID masking | - | 12 B metadata, optional 8 B address, caller's packet |
| [lap_last](../lib/lap_last.h) | Keep the previous results for up to eight settings on the card | 2.3 | `lap_last_t` 3.9 KB |
| [lap_letters](../lib/lap_letters.h) | Draw call signs with distinct letters and digits | 1.0 | none |
| [lap_pack](../lib/lap_pack.h) | Pack fields into a caller-supplied byte buffer | - | `lap_pack_t` 16 B |
| [lap_glide](../lib/lap_glide.h) | Interpolate positions between timestamped reports | - | `lap_glide_t` 400 B |
| [lap_meet](../lib/lap_meet.h) | Share short records between up to eight peers with host handover | 2.4 | `lap_meet_t` 6.6 KB |
| [lap_meet_udp](../lib/lap_meet_udp.h) | Connect a group over local UDP with network permission | 2.4 | `lap_meet_udp_t` 12 B |
| [lap_listen](../lib/lap_listen.h) | Picks a radio that reaches your frequency, opens it, comes back after a loss and has a word for what is going on | 2.4 | `lap_listen_t` 768 B |
| [lap_rxwhy](../lib/lap_rxwhy.h) | Why a radio does not run, in a sentence with the way out: who has it, what is missing ([example](#lap_rxwhy)) | 2.0 | none |
| [lap_fft](../lib/lap_fft.h) | A spectrum of the samples you read, and a tone between two bins | - | `lap_fft_t` 16 KB |
| [lap_quiet](../lib/lap_quiet.h) | Learns how loud a band usually is and says what is new | - | `lap_quiet_t` 260 B |
| [lap_alive](../lib/lap_alive.h) | Which channels of a list are in use, how often and at which hours | - | `lap_alive_t` 30 KB + `lap_alive_now_t` 38 KB |
| [lap_due](../lib/lap_due.h) | Who sends again and again, how often, and when each is due next ([example](#lap_due)) | - | `lap_due_t` 13 KB |
| [lap_beat](../lib/lap_beat.h) | Whether something comes and goes in a given beat, 60 times a second or once | - | `lap_beat_t` 32 B |
| [lap_wide](../lib/lap_wide.h) | Wide signals out of slow level sweeps, and how their widths compare to a Wi-Fi channel ([example](#lap_wide)) | - | `lap_wide_t` 4.5 KB |
| [lap_ofdm](../lib/lap_ofdm.h) | OFDM with 15 kHz between carriers in raw C6 looks, how wide and where: digital video links, LTE | - | `lap_ofdm_work_t` 27 KB + `lap_ofdm_visit_t` 984 B |
| [lap_ab](../lib/lap_ab.h) | Whether antenna B is better than A, and whether the difference is real | - | `lap_ab_t` 148 B |
| [lap_room](../lib/lap_room.h) | Whether a sender is in this room or next door ([example](#lap_room)) | - | `lap_room_t` 164 B |
| [lap_tape](../lib/lap_tape.h) | Records an RTL-SDR's raw 1.92 MS/s to the card and plays it back | 1.1 | `lap_tape_t` 328 B |

## Decoding

| Library | What it does | API | Memory |
|---|---|---|---|
| [lap_cw](../lib/lap_cw.h) | Morse: finds and reads up to eight stations at once ([example](#lap_cw)) | - | 2.4 MB at 48 kHz, 3.6 MB at 250 kHz |
| [lap_frs](../lib/lap_frs.h) | Centre frequency of each FRS channel, 1 to 22 | - | none |
| [lap_pager](../lib/lap_pager.h) | Pagers: POCSAG and FLEX, letter by letter with what was mended | - | `lap_pager_bytes()` 87 KB a channel |
| [lap_sig](../lib/lap_sig.h) | Which modulation, speed and bits an unknown burst has, its fields and check sums | - | 4 B a pair and under 128 KB |
| [lap_press](../lib/lap_press.h) | One press of a remote measured, and whether two presses carry the same code | - | `lap_press_t` 12 B |
| [lap_bits](../lib/lap_bits.h) | Lays codes over each other and counts which bits stay ([example](#lap_bits)) | - | a byte a bit |
| [lap_lay](../lib/lap_lay.h) | What each byte of an unknown packet does: fixed, counter, slow value, check sum | - | `lap_lay_t` 524 B |
| [lap_dot11](../lib/lap_dot11.h) | Wi-Fi frames as `lap_capture_read` gives them | - | `lap_dot11_t` 118 B |
| [lap_air_log](../lib/lap_air_log.h) | Read or write a 1090 or 978 MHz frame in the ADS-B card format ([example](#lap_air_log)) | - | none |
| [lap_drone](../lib/lap_drone.h) | Classify drone observations and explain each group as WATCH does ([example](#lap_drone)) | - | none |
| [lap_rid](../lib/lap_rid.h) | A drone's Remote ID out of a Wi-Fi frame: beacon or Wi-Fi Aware ([example](#lap_rid)) | - | none |
| [lap_ndef](../lib/lap_ndef.h) | What is on an NFC tag, in words, and messages to write on one | - | `lap_ndef_t` 1.4 KB |
| [lap_bthome](../lib/lap_bthome.h) | Sensor values in a Bluetooth advertisement, as Home Assistant reads them | - | `lap_bthome_t` 28 B |

## Where things are

| Library | What it does | API | Memory |
|---|---|---|---|
| [lap_sky](../lib/lap_sky.h) | Which way and how high to look for a drone or plane, and how near it will pass ([example](#lap_sky)) | - | none |
| [lap_sgp4](../lib/lap_sgp4.h) | Predict [near-Earth and deep-space satellite passes](SGP4.md) over an observing site | - | `lap_sgp4_t` 688 B per orbit and `lap_sgp4_scan_t` 184 B per search |
| [lap_stars](../lib/lap_stars.h) | Sun, moon and stars over a place at any time, sunrise and sunset | - | `lap_star_t` 20 B a star |
| [lap_spot](../lib/lap_spot.h) | Where a sender stands, from how loud it was along a drive or a walk ([example](#lap_spot)) | - | 4 KB to work in |
| [lap_cross](../lib/lap_cross.h) | Where bearings from several places meet, and how far off that may be | - | none |
| [lap_polar](../lib/lap_polar.h) | How strong it was in each direction while you or an antenna turned | 1.0 | `lap_polar_t` 360 B |
| [lap_pass](../lib/lap_pass.h) | When a satellite is nearest, and how near, from its Doppler shift ([more](PASSES.md)) | - | 24 B a reading |

## Who and when

| Library | What it does | API | Memory |
|---|---|---|---|
| [lap_blelist](../lib/lap_blelist.h) | A list of Bluetooth devices that stays readable in a busy room | - | `lap_bl_t` 13 KB |
| [lap_ids](../lib/lap_ids.h) | Names for Bluetooth makers, services and MAC addresses, from the card | 1.1 | 65 KB of its own |
| [lap_roll](../lib/lap_roll.h) | Who is new, who is here, who is away since when | - | `lap_roll_t` 17 KB |
| [lap_week](../lib/lap_week.h) | What is usual at this hour of the week | 1.0 | `lap_week_t` 2.7 KB |
| [lap_visits](../lib/lap_visits.h) | What changed at a place since you were last there | - | `lap_visits_t` 560 B |
| [lap_lanes](../lib/lap_lanes.h) | A row for each sender: when it was heard in the last hours | 1.0 | `lap_lane_t` 188 B a row |
| [lap_when](../lib/lap_when.h) | When each of a few things happened since the start | 1.0 | `lap_when_t` 12 B and 64 B a thing |
| [lap_drops](../lib/lap_drops.h) | A log of failures: when, how long, which part | 1.0 | `lap_drops_t` 3.5 KB |
| [lap_day](../lib/lap_day.h) | A date the way the board's owner writes it | 2.3 | none |
| [lap_fair](../lib/lap_fair.h) | Whether counts come out evenly, and how many it takes to say so | - | none |

## Pictures

| Library | What it does | API | Memory |
|---|---|---|---|
| [lap_plot](../lib/lap_plot.h) | Points, lines and columns in line dots with your own axes | 1.0 | `lap_plot_t` 8.0 KB |
| [lap_chart](../lib/lap_chart.h) | A round chart with rings at round distances and names that keep apart | 1.1 | `lap_chart_t` 6.3 KB |
| [lap_cloud](../lib/lap_cloud.h) | How often each level was there at each frequency ([example](#lap_cloud)) | 1.0 | `lap_cloud_bytes(512, 120)` 242 KB |
| [lap_film](../lib/lap_film.h) | A whole sitting on one page, however long it gets ([example](#lap_film)) | 1.0 | `lap_film_bytes(256, 240)` 60 KB |
| [lap_trail](../lib/lap_trail.h) | One number over time, a minute as well as a day | 1.0 | `lap_trail_t` 140 B |
| [lap_wave](../lib/lap_wave.h) | A sound as a picture, loudness and pitch | - | `lap_wave_t` 44 B |
| [lap_qr](../lib/lap_qr.h) | A code for phones to scan | 1.0 | `lap_qr_t` 684 B |
| [lap_art](../lib/lap_art.h) | A small canvas of dots for the head of a page | 2.1 | `art_t` 784 B |
| [lap_paint](../lib/lap_paint.h) | Skies, water, lamps and scenery in the board's 65536 colours, for `lap_image` | 1.1 | `lap_paint_t` 12 B and 2 B a dot |

## Touch, keys and lists

| Library | What it does | API | Memory |
|---|---|---|---|
| [lap_look](../lib/lap_look.h) | The board's own marks, standing bars and faders | 1.1 | none |
| [lap_slide](../lib/lap_slide.h) | A sheet from the bottom edge, and pages side by side | 1.1 | `lap_sheet_t` 32 B, `lap_pages_t` 32 B |
| [lap_scroll](../lib/lap_scroll.h) | A list that follows the finger | 1.1 | `lap_scroll_t` 28 B |
| [lap_edit](../lib/lap_edit.h) | A text box with a cursor and a keyboard to touch ([more](EDIT.md)) | 1.0 | `lap_edit_t` 56 B and the text |
| [lap_hidkeys](../lib/lap_hidkeys.h) | "ctrl+shift+m" and text as reports of a Bluetooth keyboard ([example](#lap_hidkeys)) | - | 8 B |
| [lap_held](../lib/lap_held.h) | What was pressed, when and for how long, as a line for each key | 1.0 | `lap_held_t` 1.5 KB |

## Games and sound

| Library | What it does | API | Memory |
|---|---|---|---|
| [lap_loop](../lib/lap_loop.h) | A fixed number of steps a second, whatever the frames do | - | `lap_loop_t` 20 B |
| [lap_game](../lib/lap_game.h) | Sprites, tile maps, collisions, particles ([more](GAMES_ASSETS.md)) | - | yours |
| [lap_assets](../lib/lap_assets.h) | PNG pictures and 3D meshes from the app or the card | 1.1 | yours |
| [lap_voices](../lib/lap_voices.h) | Up to eight sounds at once, started without delay | 2.4 | `lap_voices_t` 296 B |
| [lap_music](../lib/lap_music.h) | A four-channel tracker | 2.4 | `lap_music_player_t` 2.2 KB |

The 3D engine is not a library but part of the firmware: `lap3d.h`, and `lsdk new NAME --template 3d`.

## Files, network and the rest of the board

| Library | What it does | API | Memory |
|---|---|---|---|
| [lap_httpd](../lib/lap_httpd.h) | A small web server for phones on the network ([more](SERVER.md)) | 2.17 | `lap_httpd_t` 32 B |
| [lap_json](../lib/lap_json.h) | Reads and writes JSON without memory of its own | - | `lap_json_token` 16 B a piece |
| [lap_csv](../lib/lap_csv.h) | Reads and writes CSV, quotes and line breaks included | - | none |
| [lap_crypt](../lib/lap_crypt.h) | SHA-256, HMAC, AES, base64 | - | `lap_aes_t` 244 B, `lap_sha256_t` 104 B |
| [lap_rules](../lib/lap_rules.h) | Your app in the board's ROUTINES ([more](ROUTINES.md)) | 2.5 | none |
| [lap_c](../lib/lap_c.h) | C calls the board does not have, by their usual names ([list](C_CALLS.md)) | - | none |

# Examples

Each block is a whole app but for its head and tail, as in [CALLS.md](CALLS.md): `#include "lakeshark_app.h"`,
`<stdio.h>`, `<stdlib.h>` and `<string.h>` above it, a `LAP_APP` with `.flags = LAP_CAP_RADIO_RX` and `.draw = draw`
below. What stands under **Shows** is on the screen when the test runs it.

### lap_rxwhy

```c
#include "lap_rxwhy.h"
static void draw(void)
{
    static const lap_rx_config_t cfg = { .center_hz = 433920000, .rate_hz = 250000, .gain_tenths_db = LAP_GAIN_AUTO };
    static int h;
    static char line[64];
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    if (h <= 0 && lap_frame() % 25 == 0) h = lap_rx_open(7, &cfg);      /* there is no radio 7 */
    if (h < 0) lap_rx_why(line, sizeof(line), h, 7);
    lap_put_str(1, 1, h > 0 ? "open" : line, LAP_ATTR(LAP_YELLOW, LAP_BLACK));
}
```

**Shows** `No radio.`

### lap_cw

The samples here are made up, two letters keyed with a dot of 60 ms, so that it runs without a radio.
In an app they come from `lap_rx_read`, at 32 to 400 kHz.

```c
#include "lap_cw.h"
static void draw(void)
{
    static const char KEYED[] = "11101011101000111011101011100000000000";     /* C Q: 3 dots long, 1 short, as the book has it */
    static lap_cw_t *cw;
    static int16_t iq[2 * 1920];
    static uint32_t t;
    if (!cw) cw = lap_cw_open(48000);
    if (!cw) return;                                                            /* no memory: 2.4 MB at this rate */
    for (int i = 0; i < 1920; i++, t++) {                                       /* 40 ms, a frame */
        const int level = KEYED[t / 2880 % (sizeof(KEYED) - 1)] == '1' ? 9000 : 0, turn = t / 12 % 4;           /* 1 kHz up */
        iq[2 * i] = (int16_t)((turn == 0) * level - (turn == 2) * level + (int)(lap_random() % 200) - 100);
        iq[2 * i + 1] = (int16_t)((turn == 1) * level - (turn == 3) * level + (int)(lap_random() % 200) - 100);
    }
    lap_cw_feed(cw, iq, 1920);
    lap_cw_work(cw);
    lap_clear(LAP_UI_DIM);
    for (int i = 0, y = 0; i < LAP_CW_MAX; i++) {
        const lap_cw_station_t *s = &cw->st[i];
        if (s->state != LAP_CW_READS) continue;
        lap_printf(0, y, LAP_UI_TEXT, "%+.0f Hz, %.0f words a minute", (double)s->hz, (double)s->wpm);
        for (int k = 0; k < 20; k++) {
            const lap_cw_letter_t *l = lap_cw_at(s, (uint32_t)k);
            if (l) lap_put_str(40 - 2 * k, y + 1, lap_cw_name(l->c), l->sure > 90 ? LAP_UI_TEXT : LAP_UI_FAINT);
        }
        y += 3;
    }
}
```

**Shows** `C Q C Q`

### lap_due

Two senders of the same make on one frequency: one every 31 seconds, one every 47.

```c
#include "lap_due.h"
static void draw(void)
{
    static lap_due_t d;
    if (!d.apart_hz) {
        lap_due_init(&d, 6000);
        for (int s = 1; s < 600; s++) {
            const lap_due_event_t e = { .t_us = s * 1000000ll, .len_us = 40000, .pulses = 60, .db = -50, .hz = 1200 };
            if (s % 31 == 5 || s % 47 == 20) lap_due_add(&d, &e);
        }
    }
    lap_clear(LAP_UI_DIM);
    for (int i = 0, y = 0; i < LAP_DUE_SENDERS; i++) {
        int missed;
        if (!d.s[i].period_us) continue;
        const long long next = lap_due_next(&d.s[i], 600000000ll, &missed);
        lap_printf(0, y++, LAP_UI_TEXT, "every %u s, due in %d s", (unsigned)((d.s[i].period_us + 500000) / 1000000), (int)(next / 1000000 - 600));
    }
}
```

**Shows** `every 31 s, due in 25 s`

### lap_room

Readings of one tag: weak in the hall, strong in the kitchen.

```c
#include "lap_room.h"
static void draw(void)
{
    static const int8_t HALL[] = { -84, -79, -88, -83, -81, -86 }, KITCHEN[] = { -58, -66, -61, -55, -63, -60 };
    static const char *const SAYS[] = { "too few readings", "not sure", "it is in here", "it is somewhere else", "it came in with you" };
    lap_room_t tag = { 0 };
    lap_room_say_t say;
    for (int i = 0; i < 6; i++) {
        lap_room_put(&tag, LAP_ROOM_OUT, HALL[i]);
        lap_room_put(&tag, LAP_ROOM_IN, KITCHEN[i]);
    }
    const int what = lap_room_judge(&tag, 30, 30, &say);                       /* half a minute on each side */
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "%s: %.0f dB louder", SAYS[what], (double)say.by);
}
```

**Shows** `it is in here: 23 dB louder`

### lap_echo

Allocate `lap_echo_bytes()` bytes on an eight-byte boundary and call
`lap_echo_start` with the cell ID and centre frequency in Hz. Feed fixed-gain
I/Q at 1.92 MS/s with `lap_echo_feed`. Pass the original sample index for
each block so gaps stay on the same timeline.

Read Doppler lines with `lap_echo_line` and run `lap_echo_work` with a bounded
curve budget on each frame. A fitted speed is valid only when
`lap_echo_pass` reports a single mover. Use `app-sdk/tests/test_echo.py` to
check the library on a synthetic capture.

```c
#include "lap_echo.h"
static void draw(void)
{
    static const char *message;
    if (!message) {
        lap_echo_t *echo = malloc(lap_echo_bytes());
        message = "Echo setup failed";
        if (echo && lap_echo_start(echo, 42, 1900000000) == 0) {
            lap_echo_status_t status;
            lap_echo_status(echo, &status);
            if (status.state == LAP_ECHO_SEEKING) message = "Waiting for samples";
        }
        free(echo);
    }
    lap_put_str(2, 3, message, LAP_UI_TEXT);
}
```

**Shows** `Waiting for samples`

### Short LTE recordings

This helper needs a checkout of the firmware sources. Compile `lap_lte.c`, `lte_looks.c`, `lte_resample.c`, `lte_sync.c`, `lte_fft.c`, `lte_mib.c` and `lte_code.c` from `components/lakeshark/apps/cell` alongside the caller. The standalone app library does not include the decoder.

Allocate `lap_lte_workspace_size()` bytes with malloc and pass that buffer to `lap_lte_recording` with up to 2 million complex unsigned byte pairs. Use 1.92 MS/s or 2 to 20 MS/s. Read confirmed entries with `lte_looks_cell`. Check that `mibs >= 2` before using broadcast fields. An empty list means there was no repeatable match in those windows.

### lap_air_log

Pass each complete line without its newline to `lap_air_log_read`. Check the return value before using the frame. The reader checks the format. The aircraft decoder checks the payload. Use `lap_air_log_line` with a buffer of `LAP_AIR_LINE_MAX` bytes to write a frame with its newline.

```c
#include "lap_air_log.h"
static void draw(void)
{
    lap_air_frame_t f;
    if (lap_air_log_read("1090 1533 -18.2fs 5D4840D6F8740F r", &f, NULL) == LAP_AIR_LINE_FRAME)
        lap_printf(0, 0, LAP_UI_TEXT, "%u bytes at %lu ms", (unsigned)f.n, (unsigned long)f.ms);
}
```

**Shows** `7 bytes at 1533 ms`

### lap_drone

A location message may arrive before the sender broadcasts a Basic ID. Keep the observation in UNKNOWN until a name arrives.

```c
#include "lap_drone.h"
static void draw(void)
{
    lap_drone_group_t g = lap_drone_group(LAP_DRONE_RID, false, false);
    lap_printf(0, 0, LAP_UI_TEXT, "%s", lap_drone_reason(LAP_DRONE_RID, g, false, false, false));
}
```

**Shows** `waiting for a Basic ID`

### lap_rid

What an app does with each frame `lap_capture_read` gives it. The frame here is made up: a beacon with one message.

```c
#include "lap_rid.h"
#include <string.h>
static void draw(void)
{
    static uint8_t f[24 + 12 + 32] = { [0] = 0x80, [36] = 0xDD, 30, 0xFA, 0x0B, 0xBC, 0x0D, 1, 0x02, 0x12 };
    uint8_t ad[LAP_RID_AD];
    lap_rid_t r;
    memcpy(f + 45, "MADEUP-0001", 11);
    lap_clear(LAP_UI_DIM);
    if (lap_rid_frame(f, sizeof f, &r))
        lap_printf(0, 0, LAP_UI_TEXT, "%.20s, as Bluetooth: %d bytes", (const char *)r.msg + 2, (int)lap_rid_ad(&r, ad, sizeof ad));
}
```

**Shows** `MADEUP-0001, as Bluetooth: 31 bytes`

### lap_wide

What an app does with the levels of a sweep, 24 sweeps and more. The band here is made up: a 10 MHz signal at 2459.

```c
#include "lap_wide.h"
static void draw(void)
{
    static lap_wide_t w;
    lap_wide_say_t say[LAP_WIDE_SAYS];
    lap_wide_begin(&w, 84);
    for (int sweep = 0; sweep < 24; sweep++) {
        float dbm[84];
        for (int i = 0; i < 84; i++) dbm[i] = i >= 55 && i < 65 && sweep % 4 ? -62 : -100;
        lap_wide_row(&w, dbm);
    }
    lap_clear(LAP_UI_DIM);
    if (lap_wide_find(&w, 2400, 1, say, LAP_WIDE_SAYS))
        lap_printf(0, 0, LAP_UI_TEXT, "%.0f MHz wide, %d%% of the time%s", (double)say[0].width, say[0].busy,
                   say[0].kind == LAP_WIDE_NARROW ? ": narrow" : "");
}
```

**Shows** `10 MHz wide, 75% of the time: narrow`

### lap_spot

A walk around a corner past an access point that stands 30 m east and 20 m north of the start.

```c
#include "lap_spot.h"
#include <math.h>
static void draw(void)
{
    static float work[LAP_SPOT_GRID * LAP_SPOT_GRID];
    static lap_spot_heard_t at[24];
    static lap_spot_t spot;
    static int what = -1;
    if (what < 0) {
        for (int i = 0; i < 24; i++) {
            const float e = i < 12 ? i * 8.0f : 88, n = i < 12 ? 0 : (i - 11) * 8.0f;      /* 88 m east, then north */
            const float m = hypotf(e - 30, n - 20);
            at[i] = (lap_spot_heard_t){ e, n, -38 - 28 * log10f(m) };
        }
        what = lap_spot_find(at, 24, LAP_SPOT_WIFI, work, &spot);
    }
    lap_clear(LAP_UI_DIM);
    if (what == LAP_SPOT_PLACE) lap_printf(0, 0, LAP_UI_TEXT, "%.0f m east, %.0f m north, give or take %.0f m", (double)spot.e, (double)spot.n, (double)spot.err);
}
```

**Shows** `m east, `

### lap_sky

A drone 400 m away that comes nearer, its height counted from where it took off.

```c
#include "lap_sky.h"
#include <math.h>
static void draw(void)
{
    static const char *const SAYS[] = { "too few positions", "hovers", "turns", "comes nearer", "goes away" };
    lap_sky_point_t path[8];
    lap_sky_pass_t pass;
    for (int i = 0; i < 8; i++) path[i] = (lap_sky_point_t){ i, 400 - 12.0f * i, 60 };       /* 12 m a second, westward */
    const int what = lap_sky_pass(path, 8, 7, 5, &pass);
    const lap_sky_up_t height = { 90, LAP_SKY_TAKEOFF, 350 };
    float err, up = lap_sky_angle(&height, hypotf(316, 60), &err);
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "look %.0f degrees up, give or take %.0f", (double)up, (double)err);
    lap_printf(0, 1, LAP_UI_TEXT, "%s: %.0f m from you in %.0f s", SAYS[what], (double)pass.near_m, (double)pass.in_s);
}
```

**Shows** `comes nearer: 60 m from you in 26 s`

### lap_bits

Two presses of one remote. The second piece begins two bits late.

```c
#include "lap_bits.h"
static int bits(const char *text, uint8_t *out) { int n = 0; while (text[n]) { out[n] = text[n] == '1'; n++; } return n; }
static void draw(void)
{
    uint8_t a[32], b[32], tally[32] = { 0 };
    char row[33] = "";
    int alike, over;
    const int na = bits("110100101101000011110001", a), nb = bits("0100101101000011110110", b);
    const int at = lap_bits_lay(a, na, b, nb, 12, &alike, &over);
    lap_bits_add(tally, na, a, na, 0);
    lap_bits_add(tally, na, b, nb, at);
    for (int i = 0; i < na; i++) row[i] = tally[i] == LAP_BITS_CHANGED ? 'x' : tally[i] == LAP_BITS_ONE ? '1' : '0';
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "%s", row);
    lap_printf(0, 1, LAP_UI_TEXT, "%d of %d bits alike, the second begins at %d", alike, over, at);
}
```

**Shows** `19 of 22 bits alike, the second begins at 2`

### lap_hidkeys

What a press sends to the computer, eight bytes, and a report turned back into its name. To send it:
`lap_hid_device_send(h, r, 8)`, then eight zeros, on boards that can be a Bluetooth keyboard (API 2.6).

```c
#include "lap_hidkeys.h"
static void draw(void)
{
    uint8_t r[8];
    char name[24];
    lap_clear(LAP_UI_DIM);
    if (!lap_hid_shortcut("shift + ctrl + m", r)) return;
    lap_hid_name(r, name, sizeof(name));
    lap_printf(0, 0, LAP_UI_TEXT, "%s is %02x %02x %02x", name, r[0], r[1], r[2]);
}
```

**Shows** `CTRL+SHIFT+M is 03 00 10`

### lap_cloud

Ten seconds of the band the radio is on. A carrier that never stops comes out white, the noise green, and
what came once stays magenta.

```c
#include "lap_cloud.h"
#include "lap_listen.h"
static void draw(void)
{
    static lap_listen_t R;
    static lap_cloud_t C;
    static float db[128];
    static uint32_t seen;
    uint32_t seq;
    if (!R.rate) {
        lap_listen_init(&R, 433920000, 1000000);
        R.flags = LAP_LISTEN_NO_IQ;
        lap_cloud_init(&C, malloc(lap_cloud_bytes(128, 110)), 128, 110, -110, 1);          /* 110 levels of 1 dB */
    }
    if (lap_listen_step(&R) && lap_rx_spectrum(R.h, db, 128, &seq) == 128 && seq != seen) { seen = seq; lap_cloud_add(&C, db); }
    lap_clear(LAP_UI_DIM);
    lap_cloud_draw(&C, 0, 1, lap_cols(), lap_rows() - 1, -110, 0, -80, db);
    if (C.lines > 20) lap_printf(0, 0, LAP_UI_TEXT, "the middle is above -60 dB %.0f %% of the time", (double)lap_cloud_share(&C, 64, -60) * 100);
}
```

**Shows** `the middle is above -60 dB`

### lap_film

The same lines as a film: newest on top, and the page never runs out. Two slots become one when it is full.

```c
#include "lap_film.h"
#include "lap_listen.h"
static void draw(void)
{
    static lap_listen_t R;
    static lap_film_t F;
    static float db[128];
    static uint32_t seen;
    uint32_t seq;
    if (!R.rate) {
        lap_listen_init(&R, 433920000, 1000000);
        R.flags = LAP_LISTEN_NO_IQ;
        lap_film_init(&F, malloc(lap_film_bytes(128, 240)), 128, 240, 250, -110);          /* a slot is 250 ms at first */
    }
    if (lap_listen_step(&R) && lap_rx_spectrum(R.h, db, 128, &seq) == 128 && seq != seen) { seen = seq; lap_film_add(&F, db, 128, lap_millis()); }
    lap_clear(LAP_UI_DIM);
    lap_film_draw(&F, 0, 1, lap_cols(), lap_rows() - 1, -80, -20);
    lap_printf(0, 0, LAP_UI_TEXT, "%u s on this page", (unsigned)(F.ms / 1000));
}
```

**Shows** `s on this page`
