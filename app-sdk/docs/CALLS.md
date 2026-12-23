# Every call of API 2.15 to 2.18, in a program that runs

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
    lap_put_str(0, 1, st.receiver ? st.text : "no RTL-SDR", LAP_UI_TEXT);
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

One RTL-SDR does one thing at a time: stop before opening a receiver on it.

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
