# Runnable examples for API 2.15 through 2.23

Each block is a whole app but for its first and last lines. Put these around
one and `lsdk sim` runs it:

```text
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <string.h>

LAP_APP(.id = "try", .name = "TRY", .version = "0.1", .author = "you", .color = LAP_CYAN,
        .flags = LAP_CAP_RADIO_RX | LAP_CAP_NETWORK, .draw = draw);
```

`tests/test_calls_doc.py` builds all of them for the board, runs each in the
simulator and looks for the words under **Shows**.

- [The keyboard's three radios (2.15)](#the-keyboards-three-radios-api-215)
- [LTE cells (2.16)](#lte-cells-api-216)
- [The map (2.17)](#the-map-api-217)
- [A server (2.17)](#a-server-api-217)
- [The keyboard chips' registers (2.17)](#the-keyboard-chips-registers-api-217)
- [What the board hears (2.18)](#what-the-board-hears-api-218)
- [Menus in the window's bar (2.19)](#menus-in-the-windows-bar-api-219)
- [JPEG (2.19)](#jpeg-api-219)
- [What MAP has heard (2.20)](#what-map-has-heard-api-220)
- [How far another board is (2.21)](#how-far-another-board-is-api-221)
- [The Wi-Fi switch (2.21)](#the-wi-fi-switch-api-221)
- [How an aircraft is heard (2.22)](#how-an-aircraft-is-heard-api-222)
- [A short C6 recording (2.22)](#a-short-c6-recording-api-222)
- [Spoken alerts (2.23)](#spoken-alerts-api-223)

Since API 2.21 `lap_cols` and `lap_rows` also answer outside `draw()`, with the
size of the last picture (0 before the first). Older firmware answers 0 there,
so an app for it keeps the size it had in `draw()`.

## The keyboard's three radios, API 2.15

The start calls answer 0 when the radio has the job. Before the keyboard has
been found they answer `LAP_RX_EAGAIN`, so ask from `draw()` until it is 0.
More: [RADIO_IO.md](RADIO_IO.md#api-215-the-keyboards-three-radios).

### lap_mixrf_sweep, lap_mixrf_spectrum

Forty levels, 50 kHz apart, again and again; the newest whole sweep as bars.

```c
static void draw(void)
{
    static bool on;
    static lap_mixrf_spectrum_t s;
    if (!on) on = lap_mixrf_sweep(433000000, 50000, 40, NULL) == 0;
    lap_clear(LAP_UI_DIM);
    if (lap_mixrf_spectrum(&s) != 1) return;
    for (int i = 0; i < s.bins; i++) {
        const int high = (s.level[i] + 1200) / 40;              /* tenths of a dBm: a row for 4 dB above -120 */
        if (high > 0) lap_fill(i, 24 - high, 1, high, '|', LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLACK));
    }
    lap_printf(0, 25, LAP_UI_TEXT, "from %.2f MHz, %u steps", s.first_hz / 1e6, s.bins);
}
```

**Shows** `from 433.00 MHz, 40 steps`

### lap_mixrf_listen, lap_mixrf_level

One frequency, ten levels a second. `age` 0 is the newest.

```c
static void draw(void)
{
    static bool on;
    lap_mixrf_level_t v;
    if (!on) on = lap_mixrf_listen(433920000, false, NULL) == 0;
    lap_clear(LAP_UI_DIM);
    for (unsigned age = 0; age < 20 && lap_mixrf_level(age, &v) == 1; age++)
        lap_printf(0, (int)age, LAP_UI_TEXT, "%.2f MHz %6.1f dBm", v.hz / 1e6, v.level / 10.0);
}
```

**Shows** `433.92 MHz`

### lap_mixrf_burst

Listening with pulses keeps what an on-off remote or sensor sent: times in
microseconds, above 0 for the carrier and below 0 for the gap.

```c
static void draw(void)
{
    static bool on;
    static lap_mixrf_burst_t b;
    if (!on) on = lap_mixrf_listen(433920000, true, NULL) == 0;
    lap_clear(LAP_UI_DIM);
    if (lap_mixrf_burst(&b) != 1) { lap_put_str(0, 0, "nothing heard yet", LAP_UI_TEXT); return; }
    lap_printf(0, 0, LAP_UI_TEXT, "burst of %u pulses", b.total);
    for (int i = 0; i < b.count && i < 20; i++) lap_printf(0, 2 + i, LAP_UI_TEXT, "%+6ld us", (long)b.us[i]);
}
```

**Shows** `burst of`

### lap_mixrf_activity, lap_mixrf_row

Energy on 2400 to 2483 MHz, a character for each MHz, newest row on top.

```c
static void draw(void)
{
    static bool on;
    static lap_mixrf_row_t r;
    if (!on) on = lap_mixrf_activity() == 0;
    lap_clear(LAP_UI_DIM);
    lap_put_str(0, 0, "2400 MHz", LAP_UI_TEXT);
    for (unsigned age = 0; age < 20 && lap_mixrf_row(age, &r) == 1; age++)
        for (int i = 0; i < LAP_MIXRF_CHANNELS; i++)
            if (r.hit[i]) lap_put_cell(i * lap_cols() / LAP_MIXRF_CHANNELS, 2 + (int)age, '#', LAP_ATTR(LAP_MAGENTA | LAP_BRIGHT, LAP_BLACK));
}
```

**Shows** `#`

### lap_mixrf_packets, lap_mixrf_packet

nRF24 packets on one channel with one 3-byte address and one width.

```c
static void draw(void)
{
    static bool on;
    static lap_mixrf_packet_t p;
    if (!on) on = lap_mixrf_packets(76, 0xE7E7E7, 8, true) == 0;    /* 2476 MHz, 8 bytes, only a right CRC */
    lap_clear(LAP_UI_DIM);
    for (unsigned age = 0; age < 16 && lap_mixrf_packet(age, &p) == 1; age++) {
        lap_printf(0, (int)age, LAP_UI_TEXT, "ch %u:", p.channel);
        for (int i = 0; i < p.length; i++) lap_printf(8 + i * 3, (int)age, LAP_UI_TEXT, "%02X", p.data[i]);
    }
}
```

**Shows** `ch 76:`

### lap_mixrf_nfc, lap_mixrf_nfc_point

What the NFC loop feels: the field of another reader, and cards laid on it.

```c
static void draw(void)
{
    static const char *const RESULT[] = { "nothing", "noise", "an answer", "the same answer twice" };
    static bool on;
    lap_mixrf_nfc_point_t p;
    if (!on) on = lap_mixrf_nfc(true) == 0;                     /* true: ask for cards too */
    lap_clear(LAP_UI_DIM);
    for (unsigned age = 0; age < 20 && lap_mixrf_nfc_point(age, &p) == 1; age++)
        lap_printf(0, (int)age, LAP_UI_TEXT, p.card ? "card: %s" : "field: %s",
                   p.card ? RESULT[p.result & 3] : p.level ? "a reader is near" : "quiet");
}
```

**Shows** `card: `

### lap_mixrf_status

Who has each radio, what it does, and what happened last in plain words.

```c
static void draw(void)
{
    static const char *const NAME[] = { "sub-GHz", "2.4 GHz", "NFC" };
    lap_mixrf_status_t st;
    lap_clear(LAP_UI_DIM);
    if (lap_mixrf_status(&st, sizeof(st)) != 0) return;
    if (!(st.mine & LAP_MIXRF_SUBGHZ)) lap_mixrf_listen(915000000, false, NULL);
    for (int i = 0; i < 3; i++)
        lap_printf(0, i, LAP_UI_TEXT, "%-8s %s, %s", NAME[i], st.present >> i & 1 ? "fitted" : "missing",
                   st.owner[i] == LAP_MIXRF_MINE ? "mine" : st.owner[i] == LAP_MIXRF_FREE ? "free" : "in use");
    lap_put_str(0, 4, st.text, LAP_UI_TEXT);
}
```

**Shows** `sub-GHz  fitted, mine`

### lap_mixrf_stop

Give a radio back, for a packet or tag call that wants the same chip. What it
had read goes with it.

```c
static void draw(void)
{
    static int frames;
    lap_mixrf_status_t st;
    if (lap_mixrf_status(&st, sizeof(st)) != 0) return;
    if (frames < 100 && !(st.mine & LAP_MIXRF_24G)) lap_mixrf_activity();
    if (++frames == 100) lap_mixrf_stop(LAP_MIXRF_24G);         /* or LAP_MIXRF_ALL */
    lap_clear(LAP_UI_DIM);
    lap_put_str(0, 0, st.mine & LAP_MIXRF_24G ? "listening" : frames < 100 ? "starting" : "given back", LAP_UI_TEXT);
}
```

**Shows** `given back`

## LTE cells, API 2.16

Needs an RTL-SDR on the board's USB. More: [CELLS.md](CELLS.md).

### lap_cell_bands

The bands the search covers. The index is what `lap_cell_start` takes.

```c
static void draw(void)
{
    static lap_cell_band_t band[16];
    const int n = lap_cell_bands(band, 16);
    lap_clear(LAP_UI_DIM);
    for (int i = 0; i < n; i++)
        lap_printf(0, i, LAP_UI_TEXT, "%2d  band %-3u %4lu to %4lu MHz  %s", i, band[i].band,
                   (unsigned long)(band[i].low_hz / 1000000), (unsigned long)(band[i].high_hz / 1000000), band[i].region);
}
```

**Shows** `band 12`

### lap_cell_start, lap_cell_status

Search every band once and say how far it is.

```c
static void draw(void)
{
    static bool on;
    lap_cell_status_t st;
    if (!on) on = lap_cell_start(LAP_CELL_ALL_BANDS, 0, 0) == LAP_RX_OPENING;
    lap_clear(LAP_UI_DIM);
    if (lap_cell_status(&st) < 0) return;
    lap_printf(0, 0, LAP_UI_TEXT, "%u found, %u%% of this band", st.found, st.percent);
    lap_put_str(0, 1, st.receiver ? st.text : "no receiver", LAP_UI_TEXT);
}
```

**Shows** `of this band`

### lap_cell_serial, lap_cells, lap_cell_mhz

Copy the list only when it changed, strongest first.

```c
static void draw(void)
{
    static lap_cell_t cell[32];
    static uint32_t serial = UINT32_MAX;
    static int n;
    static bool on;
    if (!on) on = lap_cell_start(LAP_CELL_ALL_BANDS, 0, LAP_CELL_KEEP_GOING) == LAP_RX_OPENING;
    if (serial != lap_cell_serial()) {
        serial = lap_cell_serial();
        n = lap_cells(cell, 32, sizeof(cell[0]), LAP_CELLS_BY_LEVEL);
    }
    lap_clear(LAP_UI_DIM);
    for (int i = 0; i < n; i++)
        lap_printf(0, i, LAP_UI_TEXT, "%-12s %7.1f MHz %4d dBm", cell[i].name, lap_cell_mhz(&cell[i]), cell[i].level_tenths / 10);
}
```

**Shows** ` MHz `

### lap_cell_levels

Follow one channel and list a cell's newest levels, for turning an antenna.

```c
static void draw(void)
{
    static lap_cell_t cell;
    static lap_cell_level_t level[20];
    static bool on;
    if (!on) on = lap_cell_start(LAP_CELL_ALL_BANDS, 0, LAP_CELL_KEEP_GOING) == LAP_RX_OPENING;
    lap_clear(LAP_UI_DIM);
    if (lap_cells(&cell, 1, sizeof(cell), LAP_CELLS_BY_LEVEL) < 1) return;
    static uint32_t followed;
    if (!followed) { followed = cell.hz; lap_cell_start(0, followed, LAP_CELL_KEEP_GOING); }
    const int n = lap_cell_levels(cell.id, level, 20);
    lap_printf(0, 0, LAP_UI_TEXT, "levels of %s", cell.name);
    for (int i = 0; i < n; i++)
        lap_printf(0, 2 + i, LAP_UI_TEXT, "%5.1f dBm, %lu s ago", level[i].level_tenths / 10.0, (unsigned long)level[i].age_s);
}
```

**Shows** ` s ago`

### lap_cell_check_text

What the board noticed about a cell, in words. It says what was measured and
nothing about why.

```c
static void draw(void)
{
    static lap_cell_t cell[8];
    static bool on;
    char words[96];
    if (!on) on = lap_cell_start(LAP_CELL_ALL_BANDS, 0, LAP_CELL_KEEP_GOING) == LAP_RX_OPENING;
    const int n = lap_cells(cell, 8, sizeof(cell[0]), LAP_CELLS_BY_NEWEST | LAP_CELLS_ONLY_CHECK);
    int y = 1;
    lap_clear(LAP_UI_DIM);
    lap_put_str(0, 0, "marked to check:", LAP_UI_TEXT);
    for (int i = 0; i < n; i++)
        for (uint32_t bit = 1; bit <= LAP_CELL_CHECK_NEIGHBOURS; bit <<= 1)
            if (lap_cell_check_text(cell[i].id, bit, words, sizeof(words)) == 1) lap_put_str(0, y++, words, LAP_UI_TEXT);
}
```

**Shows** `marked to check:`

### lap_cell_operator

A network's name from its two numbers, and how many digits the second has.

```c
static void draw(void)
{
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "310-410 is %s", lap_cell_operator(310, 410, 3));
}
```

**Shows** `310-410 is AT&T`

### lap_cell_stop

One radio does one thing at a time: stop before opening a receiver on it.

```c
static void draw(void)
{
    static int frames;
    lap_cell_status_t st;
    if (++frames == 1) lap_cell_start(LAP_CELL_ALL_BANDS, 0, LAP_CELL_KEEP_GOING);
    if (frames == 100) lap_cell_stop();
    lap_clear(LAP_UI_DIM);
    if (lap_cell_status(&st) >= 0) lap_put_str(0, 0, st.mine ? "searching" : "the receiver is free", LAP_UI_TEXT);
}
```

**Shows** `the receiver is free`

## The map, API 2.17

No permission. Only in `draw()`, the map first. More: [MAPS.md](MAPS.md).

### lap_map_draw

The board's map around you, from the card.

```c
static void draw(void)
{
    static lap_map_view_t view = { .size = sizeof(view) };
    lap_gps_t g;
    lap_clear(LAP_UI_DIM);
    if (!lap_gps(&g) || !g.fix) { lap_put_str(0, 0, "no fix yet", LAP_UI_TEXT); return; }
    lap_map_draw(0, 1, lap_cols(), lap_rows() - 1, g.lat, g.lon, 13, LAP_MAP_NAMES, &view);
    lap_printf(0, 0, LAP_UI_TEXT, "zoom %u, %.0f ft a column %s", view.zoom, view.m_per_col * 3.28084, view.text);
}
```

**Shows** `zoom 13`

### lap_map_path, lap_map_ring

A route and a mile round where it starts, drawn in dots over the map.

```c
static void draw(void)
{
    static const lap_geo_t WAY[] = { { 42.3601, -71.0589 }, { 42.3676, -71.0536 }, { 42.3716, -71.0666 } };
    static lap_map_view_t view = { .size = sizeof(view) };
    lap_clear(LAP_UI_DIM);
    lap_map_draw(0, 1, lap_cols(), lap_rows() - 1, WAY[0].lat, WAY[0].lon, 13, 0, &view);
    lap_map_path(WAY, 3, LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLACK), 0);
    lap_map_ring(WAY[0].lat, WAY[0].lon, 1609, LAP_ATTR(LAP_CYAN, LAP_BLACK), LAP_MAP_DASHED);
    lap_put_str(0, 0, "a route, and a mile round its start", LAP_UI_TEXT);
}
```

**Shows** `a route, and a mile round its start`

### lap_map_at, lap_map_cell

From a cell to a place, for a finger, and from a place back to its cell.

```c
static void draw(void)
{
    static lap_map_view_t view = { .size = sizeof(view) };
    static lap_geo_t mark = { 42.3601, -71.0589 };
    lap_touch_t t;
    int cw, ch, x, y;
    lap_clear(LAP_UI_DIM);
    lap_map_draw(0, 1, lap_cols(), lap_rows() - 1, 42.3601, -71.0589, 13, 0, &view);
    lap_cell_px(&cw, &ch);
    if (lap_touch(&t) && t.down) lap_map_at(t.x / cw, t.y / ch, &mark);
    if (lap_map_cell(mark.lat, mark.lon, &x, &y)) lap_put_glass(x, y, "X here", LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLACK));
    lap_printf(0, 0, LAP_UI_TEXT, "%.4f %.4f", mark.lat, mark.lon);
}
```

**Shows** `X here`

### lap_map_last

Where MAP was last looking, for an app that starts without a fix.

```c
static void draw(void)
{
    lap_geo_t at = { 39.5, -98.35 };
    int zoom = 4;
    const bool known = lap_map_last(&at, &zoom);
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "%s: %.2f %.2f, zoom %d", known ? "MAP was at" : "start with", at.lat, at.lon, zoom);
}
```

**Shows** `zoom`

### lap_geo_range

How far, and which way to point.

```c
static void draw(void)
{
    double bearing;
    const double m = lap_geo_range(42.3601, -71.0589, 40.7128, -74.0060, &bearing);
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "Boston to New York: %.0f mi, %.0f degrees", m / 1609.344, bearing);
}
```

**Shows** `Boston to New York: 190 mi, 233 degrees`

## A server, API 2.17

Any port from 1024 up, after the owner's yes. For web pages use
[lap_httpd.h](../lib/lap_httpd.h), which does all of this. More:
[SERVER.md](SERVER.md).

### lap_tcp_listen, lap_tcp_accept, lap_tcp_finish

Answer every caller with one line, and hang up once it is sent. Try it with
`telnet` or `nc` on port 7000.

```c
static void draw(void)
{
    static int door, calls;
    char ip[16];
    if (!door) door = lap_tcp_listen(7000);
    lap_clear(LAP_UI_DIM);
    const int st = door > 0 ? lap_tcp_state(door) : door;
    lap_put_str(0, 0, st == LAP_TCP_LISTENING ? "open on port 7000" : st == LAP_NET_EACCES ? "not let in" : "asking", LAP_UI_TEXT);
    const int who = st == LAP_TCP_LISTENING ? lap_tcp_accept(door, ip, sizeof(ip)) : 0;
    if (who > 0) {
        lap_tcp_send(who, "Hello from the board\r\n", 22);
        lap_tcp_finish(who);
        calls++;
    }
    lap_printf(0, 1, LAP_UI_TEXT, "%d calls", calls);
}
```

**Shows** `open on port 7000`

### lap_tcp_unsent

Send something long without filling the queue: add more when it has drained.

```c
static void draw(void)
{
    static int door, who, line;
    char ip[16], text[32];
    if (!door) door = lap_tcp_listen(7001);
    if (door > 0 && who <= 0) { who = lap_tcp_accept(door, ip, sizeof(ip)); line = 0; }
    while (who > 0 && line < 1000 && lap_tcp_unsent(who) < 2048) {
        const int n = snprintf(text, sizeof(text), "line %d\r\n", ++line);
        if (lap_tcp_send(who, text, n) != n) { lap_tcp_close(who); who = 0; }
    }
    if (who > 0 && line == 1000) { lap_tcp_finish(who); who = 0; }
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "%d lines sent", line);
}
```

**Shows** `lines sent`

## The keyboard chips' registers, API 2.17

For a radio the app is running. More, and what is refused:
[CHIPS.md](CHIPS.md).

### lap_mixrf_spi, lap_mixrf_spi_result

Read one register: the CC1101's own idea of how far off the signal is. Ask,
and collect the answer on a later frame.

```c
static void draw(void)
{
    static const uint8_t ASK[2] = { 0xC0 | 0x32, 0 };           /* FREQEST, a status register */
    static int ticket;
    static bool on;
    static float khz;
    uint8_t got[2];
    if (!on) on = lap_mixrf_listen(433920000, false, NULL) == 0;
    if (on && ticket <= 0) ticket = lap_mixrf_spi(LAP_MIXRF_SUBGHZ, ASK, 2);
    const int n = ticket > 0 ? lap_mixrf_spi_result(ticket, got, 2) : LAP_RX_EAGAIN;
    if (n != LAP_RX_EAGAIN) ticket = 0;
    if (n == 2) khz = (float)(int8_t)got[1] * 1.587f;
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "off by %+.1f kHz", (double)khz);
}
```

**Shows** `off by `

Write one: a narrower filter while it listens. A write answers with the chip's
status bytes, and one that could transmit answers `LAP_RX_EACCES` at once.

```c
static void draw(void)
{
    static const uint8_t NARROW[2] = { 0x10, 0xC8 };            /* MDMCFG4: 102 kHz, same data rate */
    static const uint8_t SEND[1] = { 0x35 };                    /* the strobe that would transmit */
    static bool on;
    static int ticket;
    static const char *said = "waiting";
    uint8_t got[2];
    if (!on) on = lap_mixrf_listen(433920000, false, NULL) == 0;
    if (on && !ticket) {
        const int t = lap_mixrf_spi(LAP_MIXRF_SUBGHZ, NARROW, 2);
        if (t > 0) ticket = t;
    }
    if (ticket > 0 && lap_mixrf_spi_result(ticket, got, 2) == 2) { said = "filter set"; ticket = -1; }
    lap_clear(LAP_UI_DIM);
    lap_put_str(0, 0, said, LAP_UI_TEXT);
    if (on && lap_mixrf_spi(LAP_MIXRF_SUBGHZ, SEND, 1) == LAP_RX_EACCES) lap_put_str(0, 1, "sending is refused", LAP_UI_TEXT);
}
```

**Shows** `filter set`

## What the board hears, API 2.18

Weather sensors, balloons, dog collars, pager channels, LoRa and Z-Wave nodes,
aircraft. Needs `LAP_CAP_RADIO_RX`. More, with every kind and figure:
[HEARD.md](HEARD.md).

### lap_hear_start, lap_heard

Every weather sensor around, with its temperature.

```c
static void draw(void)
{
    static lap_heard_t h[16];
    static bool asked;
    if (!asked) asked = lap_hear_start(LAP_HEAR_SENSORS) == LAP_RX_OPENING;
    const int n = lap_heard(LAP_HEAR_SENSORS, h, 16, sizeof(h[0]));
    lap_clear(LAP_UI_DIM);
    for (int i = 0; i < n; i++)
        if (h[i].has & LAP_HEARD_TEMP)
            lap_printf(0, i, LAP_UI_TEXT, "%s %s: %.1f F", h[i].name, h[i].id, (double)(h[i].temp_c * 1.8f + 32));
}
```

**Shows** `Acurite tower 1A2F: `

### lap_hear_status, lap_hear_stop

Listen until the first balloon was heard, then give the radio back.

```c
static void draw(void)
{
    static lap_heard_t h[4];
    static bool asked;
    static int n;
    lap_hear_status_t st;
    if (!asked) asked = lap_hear_start(LAP_HEAR_SONDES) == LAP_RX_OPENING;
    if (asked && n <= 0) n = lap_heard(LAP_HEAR_SONDES, h, 4, sizeof(h[0]));
    const int rc = lap_hear_status(&st);
    if (n > 0 && st.mine) lap_hear_stop();
    lap_clear(LAP_UI_DIM);
    if (rc < 0) lap_put_str(0, 0, st.text, LAP_UI_TEXT);            /* EXPERIMENTS is not on this board yet */
    else lap_put_str(0, 0, st.mine ? "listening" : "the radio is free", LAP_UI_TEXT);
    if (n > 0) lap_printf(0, 1, LAP_UI_TEXT, "%s at %.0f ft", h[0].id, (double)(h[0].alt_m / 0.3048f));
}
```

**Shows** `the radio is free`

## Menus in the window's bar, API 2.19

More: [MENUS.md](MENUS.md).

### lap_menu_bar, lap_menu_is_open

Menus where there is a desktop window, a key where there is none.

```c
static bool grid = true;
static void draw(void)
{
    const lap_menu_t rows[] = {
        { "View", 0, 0, LAP_MENU_TITLE },
        { "Grid", "G", 1, grid ? LAP_MENU_CHECK : 0 },
    };
    const int pick = lap_menu_bar(rows, 2);
    if (pick == 1) grid = !grid;
    lap_clear(LAP_UI_DIM);
    if (pick == LAP_SYS_EUNSUPPORTED) lap_put_str(0, 0, "no window: G turns the grid", LAP_UI_TEXT);
    else lap_put_str(0, 0, lap_menu_is_open() ? "choosing" : grid ? "grid on" : "grid off", LAP_UI_TEXT);
}
```

**Shows** `no window: G turns the grid`

## JPEG, API 2.19

More: [JPEG.md](JPEG.md).

### lap_jpeg_encode, lap_jpeg_info, lap_jpeg_decode

A picture of the app's own to a JPEG and back, at half its size.

```c
static void draw(void)
{
    static uint16_t px[64 * 48], half[32 * 24];
    static uint8_t jpg[8192];
    static int n, w, h, rc = -1;
    if (!n) {
        for (int i = 0; i < 64 * 48; i++) px[i] = (uint16_t)(i % 64 / 2 << 11 | i / 64);
        n = lap_jpeg_encode(px, 64, 48, 85, jpg, sizeof(jpg));
        if (n > 0 && lap_jpeg_info(jpg, (size_t)n, &w, &h) == 0) rc = lap_jpeg_decode(jpg, (size_t)n, half, w / 2, h / 2);
    }
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "%d x %d, %s", w, h, rc == 0 ? "read back" : "not read");
    if (rc == 0) lap_image(0, 2, 16, 6, half, w / 2, h / 2, 1);
}
```

**Shows** `64 x 48, read back`

## What MAP has heard, API 2.20

MAP keeps what the board hears with a place, whichever screen heard it, until a
restart. These need LAP_CAP_RADIO_RX, and change no radio.

### lap_map_mark

A dot and its name on the app's map. Call it for what matters most first: a
later name that would cover another is left out, and only its dot is drawn.

```c
static void draw(void)
{
    static lap_map_view_t view = { .size = sizeof(view) };
    lap_clear(LAP_UI_DIM);
    lap_map_draw(0, 1, lap_cols(), lap_rows() - 1, 42.3601, -71.0589, 13, 0, &view);
    const int named = lap_map_mark(42.3601, -71.0589, "HARBOR", LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLACK), LAP_MAP_BIG);
    lap_map_mark(42.3676, -71.0536, "PIER 4", LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLACK), 0);
    lap_put_str(0, 0, named == 1 ? "a place with its name" : "a place", LAP_UI_TEXT);
}
```

**Shows** `a place with its name`

### lap_map_things, lap_map_track

The newest things first, and the places one of them has been. The board's own
way is among them, as LAP_THING_ME.

```c
static void draw(void)
{
    static lap_map_thing_t t[12];
    static lap_map_fix_t way[64];
    static int n;
    static uint32_t at;
    if (!at || lap_millis() - at > 1000) { at = lap_millis() | 1; n = lap_map_things(t, 12, sizeof(t[0]), 0); }
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "%d things with a place", n < 0 ? 0 : n);
    for (int i = 0; i < n; i++) {
        const int places = lap_map_track(t[i].kind, t[i].id, way, 64, sizeof(way[0]));
        lap_printf(0, 1 + i, LAP_UI_TEXT, "%-15s %d places, %lu s ago", t[i].name, places, (unsigned long)t[i].age_s);
    }
}
```

**Shows** `things with a place`

### lap_talk_read, lap_talk_seq

Who spoke last in P25, DMR or NXDN, read again only when something was added.

```c
static void draw(void)
{
    static lap_talk_t t[12];
    static int n;
    static uint32_t seen;
    if (!seen || seen != lap_talk_seq() + 1) { seen = lap_talk_seq() + 1; n = lap_talk_read(t, 12, sizeof(t[0]), 0); }
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "%d calls in the log", n < 0 ? 0 : n);
    for (int i = 0; i < n; i++)
        lap_printf(0, 1 + i, LAP_UI_TEXT, "TG %-8lu from %-8lu %3lu s%s", (unsigned long)t[i].talkgroup, (unsigned long)t[i].radio,
                   (unsigned long)((t[i].began_ms - t[i].ended_ms) / 1000), t[i].flags & LAP_TALK_ENC ? "  encrypted" : "");
}
```

**Shows** `calls in the log`

### lap_pages_read

The last pages, whichever receiver took them.

```c
static void draw(void)
{
    static lap_page_log_t p[8];
    static int n;
    static uint32_t at;
    if (!at || lap_millis() - at > 1000) { at = lap_millis() | 1; n = lap_pages_read(p, 8, sizeof(p[0]), 0); }
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "%d pages in the log", n < 0 ? 0 : n);
    for (int i = 0; i < n; i++)
        lap_printf(0, 1 + i, LAP_UI_TEXT, "%8lu %4lu s ago  %.30s", (unsigned long)p[i].address, (unsigned long)p[i].age_s, p[i].text);
}
```

**Shows** `pages in the log`

### lap_xlate_load, lap_xlate_loading

A language's dictionary from the card, before anything is translated with it.

```c
static void draw(void)
{
    static int asked;
    if (!asked) { asked = 1; lap_xlate_load(LAP_LANG_DE); }
    lap_clear(LAP_UI_DIM);
    lap_printf(0, 0, LAP_UI_TEXT, "German: %s", lap_xlate_lang_ready(LAP_LANG_DE) ? "ready" : lap_xlate_loading(LAP_LANG_DE) ? "loading" : "not on the card");
}
```

**Shows** `German:`

### lap_observe_v1

A reading another station sent over the air, with its place, for MAP's weather
and coverage. The source is `LAP_OBS_MT` (Meshtastic) or `LAP_OBS_BEAM`; the
board's own sensors are not an app's to report, and MAP marks what an app gives
as unverified. The numbers here stand for a message your app has just decoded.

```c
static void draw(void)
{
    static uint32_t seq;
    static int rc = -1;
    lap_gps_t g;
    lap_clear(LAP_UI_DIM);
    if (!lap_gps(&g) || !g.fix) { lap_put_str(0, 0, "no fix yet", LAP_UI_TEXT); return; }
    if (rc != 0) {
        lap_observation_t o = { .size = sizeof(o), .version = 1, .source = LAP_OBS_BEAM, .metric = LAP_OBS_TEMP,
                                .flags = LAP_OBS_LOCATED, .reporter = 1, .seq = ++seq,
                                .lat_e7 = (int32_t)(g.lat * 1e7), .lon_e7 = (int32_t)(g.lon * 1e7),
                                .value = 2150, .name = "PORCH" };          /* 21.50 C */
        rc = lap_observe_v1(&o);
    }
    lap_put_str(0, 0, rc == 0 ? "MAP has the reading" : "later", LAP_UI_TEXT);
}
```

**Shows** `MAP has the reading`

## Levels, API 2.20

In `lakeshark_ui.h`, no permission needed.

### lap_ui_levels, lap_ui_levels_rows, lap_ui_levels_hit, lap_ui_levels_drag, lap_ui_real_keys

Volume and squelch in one control at the bottom. It asks how many rows it
wants every frame, so the numbers above get the rest when a keyboard is
plugged in.

```c
static float level[2] = { 0.40f, 0.10f };
static void draw(void)
{
    static const char *const NAME[2] = { "VOLUME", "SQUELCH" };
    static const uint8_t HUE[2] = { LAP_GREEN, LAP_CYAN };
    static char value[2][8];
    lap_level_t l[2] = { 0 };
    lap_touch_t t;
    int i, cw = 1, ch = 1;
    float f;
    lap_cell_px(&cw, &ch);
    if (lap_ui_levels_drag(&i, &f)) level[i] = f;                   /* 2: the place to save it */
    else if (lap_touch(&t) && t.down) switch (lap_ui_levels_hit(t.x / cw, t.y / ch, &i, &f)) {
    case LAP_UI_PART_DOWN: level[i] = level[i] > 0.01f ? level[i] - 0.01f : 0; break;
    case LAP_UI_PART_UP:   level[i] = level[i] < 0.99f ? level[i] + 0.01f : 1; break;
    case LAP_UI_PART_BAR:  level[i] = f; break;
    }
    for (i = 0; i < 2; i++) {
        snprintf(value[i], sizeof(value[i]), "%d%%", (int)(level[i] * 100 + 0.5f));
        l[i].label = NAME[i]; l[i].value = value[i]; l[i].frac = level[i]; l[i].hue = HUE[i];
    }
    const int rows = lap_ui_levels_rows(lap_cols());
    lap_clear(LAP_UI_DIM);
    lap_put_str(0, 0, lap_ui_real_keys() ? "keyboard on" : "touch only", LAP_UI_TEXT);
    lap_ui_levels(0, lap_rows() - rows, lap_cols(), rows, l, 2);
}
```

**Shows** `40%`

## How far another board is, API 2.21

Two boards with the LR2021 time a radio signal there and back. Needs
`LAP_CAP_RADIO_TX`. The rules and the figures: [DISTANCE.md](DISTANCE.md).

### lap_range_start, lap_range_read

The same program on both boards: each one asks, and answers the other.

```c
static void draw(void)
{
    static float m[9];
    static int n = -1;
    lap_range_hit_t h;
    if (n < 0) {
        const lap_range_config_t c = { .pair = 7, .ask_ms = 150, .dbm = 10 };
        n = lap_range_start(&c) == LAP_RX_OPENING ? 0 : -1;
    }
    while (lap_range_read(&h, 1) == 1) m[n++ % 9] = h.m;
    lap_clear(LAP_UI_DIM);
    float s[9];                                     /* the middle one of nine */
    memcpy(s, m, sizeof(s));
    for (int i = 1; i < 9; i++) for (int j = i; j > 0 && s[j - 1] > s[j]; j--) { const float t = s[j]; s[j] = s[j - 1]; s[j - 1] = t; }
    if (n >= 9) lap_printf(0, 0, LAP_UI_TEXT, "about %.0f ft", (double)((s[4] + 5.6f) / 0.3048f));
}
```

**Shows** `about `

### lap_range_status, lap_range_stop

How many questions were answered; stops after twenty.

```c
static void draw(void)
{
    static bool asked;
    lap_range_status_t s;
    const lap_range_config_t c = { .pair = 7, .ask_ms = 100, .dbm = 0 };
    if (!asked) asked = lap_range_start(&c) == LAP_RX_OPENING;
    lap_clear(LAP_UI_DIM);
    if (lap_range_status(&s) || !s.can) return;
    lap_printf(0, 0, LAP_UI_TEXT, "%s, %u of %u", s.state == LAP_RANGE_ON ? "measuring" : "stopped", (unsigned)s.measured, (unsigned)s.asked);
    if (s.asked >= 20) lap_range_stop();
}
```

**Shows** `stopped, `

## The Wi-Fi switch, API 2.21

### lap_wifi_on

`lap_wifi_scan` starts the Wi-Fi for a moment where it is off. An app that
scans by itself asks here first and leaves it off.

```c
static void draw(void)
{
    static bool asked;
    const bool on = lap_wifi_on();
    if (on && !asked) asked = lap_wifi_scan();
    lap_clear(LAP_UI_DIM);
    lap_put_str(0, 0, on ? "Wi-Fi is on" : "Wi-Fi is off, not scanning", LAP_UI_TEXT);
}
```

**Shows** `Wi-Fi is on`

## How an aircraft is heard, API 2.22

### lap_aircraft_heard

Which link hears an aircraft that `lap_aircraft` lists, and what its position is
worth. The made-up aircraft here are the board's own demo; leave that line out
for real ones. The rules: [AIRCRAFT.md](AIRCRAFT.md).

```c
static void draw(void)
{
    static lap_aircraft_t air[8];
    static bool asked;
    if (!asked) { asked = true; lap_aircraft_demo(true); }
    const int n = lap_aircraft(air, 8);
    lap_clear(LAP_UI_DIM);
    for (int i = 0; i < n; i++) {
        lap_aircraft_heard_t h;
        if (!lap_aircraft_heard(air[i].icao, &h)) continue;
        const char *place = h.place == LAP_AIR_AGREED ? "place agreed" : h.place == LAP_AIR_NO_PLACE ? "no place" : "place not sure";
        if (h.age_ms[LAP_AIR_1090] != UINT32_MAX)
            lap_printf(0, i, LAP_UI_TEXT, "%s 1090 %lu s ago, %s", h.tail, (unsigned long)(h.age_ms[LAP_AIR_1090] / 1000), place);
    }
}
```

**Shows** `1090 0 s ago, place`

### lap_air_picture

Read up to eight recent fixes without starting a receiver. The count is
zero during aircraft replay. A negative result means the call failed.

```c
static void draw(void)
{
    lap_air_fix_t fixes[8];
    int n = lap_air_picture(fixes, 8);
    lap_clear(LAP_UI_DIM);
    lap_put_str(0, 0, "Recent air fixes", LAP_UI_TEXT);
    if (n < 0) lap_printf(0, 1, LAP_UI_TEXT, "Receiver error %d", n);
    if (!n) lap_put_str(0, 1, "No recent fixes", LAP_UI_DIM);
    for (int i = 0; i < n; i++)
        lap_printf(0, i+1, LAP_UI_TEXT, "%s  %lu ms ago", fixes[i].label,
                   (unsigned long)fixes[i].age_ms);
}
```

**Shows** `Recent air fixes`

## A short C6 recording, API 2.22

### lap_c6_start, lap_c6_read, lap_c6_stop

The simulator has no Hosted radio. On a board with the receiver image
this example asks for one buffer at 2442 MHz. It releases the radio
after the first complete burst or an error. Samples are interleaved
signed I and Q pairs. The buffer belongs in app memory, outside the stack.

```c
static void draw(void)
{
    static int16_t iq[2 * LAP_C6_PAIRS];
    static bool asked, waiting;
    static int result;
    if (!asked) {
        lap_c6_plan_t p = { .center_hz = 2442000000u, .steps = 1,
                            .rate_hz = 16000000, .gain = -1 };
        asked = true;
        result = lap_c6_start(&p);
        waiting = result == 0;
    }
    if (waiting) {
        lap_c6_look_t look;
        result = lap_c6_read(iq, LAP_C6_PAIRS, &look);
        if (result != 0) {
            lap_c6_stop();
            waiting = false;
        }
    }
    lap_clear(LAP_UI_DIM);
    lap_put_str(0, 0, "C6 burst", LAP_UI_TEXT);
    lap_printf(0, 1, LAP_UI_TEXT, result < 0 ? "Error %d" : "%d pairs", result);
}
```

**Shows** `C6 burst`

## Spoken alerts, API 2.23

### lap_say_voice, lap_say_ranked

Offer the message once. If APP ALERTS is off or the board is muted the app can still show its reading.

```c
static void draw(void)
{
    static bool offered, queued;
    char id[17];
    if (!offered) {
        offered = true;
        queued = lap_say_ranked("Radar contact N123AB at 2 miles.", LAP_SAY_NORMAL);
    }
    lap_clear(LAP_UI_DIM);
    lap_put_str(0, 0, "Radar contact N123AB", LAP_UI_TEXT);
    if (lap_say_voice(id, sizeof id))
        lap_printf(0, 1, LAP_UI_TEXT, "Voice %s  %s", id, queued ? "queued" : "skipped");
}
```

**Shows** `Radar contact N123AB`
