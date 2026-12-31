# Pure app libraries

[All libraries on one page](../docs/LIBRARIES.md): what each is for, its memory, the API it needs, and
short programs that a test runs. This page has the longer notes.

`lap.py`, `lsdk` and both
simulator builds compile `app-sdk/lib/*.c` alongside app sources; section GC
discards unused functions. They add **no firmware exports**, and what they
remember is yours: a `static` or a `malloc` of the size the page names. Only `lap_cw` and `lap_httpd` ask
for memory themselves. Project sources may be top-level C or under `src/`.

SDK 2.5 also supplies `lap_assets.h` (budgeted PNG/L3M1 decoding and async SD
loads), `lap_game.h` (sprites/maps/collision/particles/shake/fades) and
`lap_music.h` (four-channel LTM1 tracker on the Phase 2 PCM mixer). These use
caller-owned memory; the asset file and music adapters import the existing
SD/mixer services. See [games/assets contracts](../docs/GAMES_ASSETS.md) and
the `arcade2d` / `flight3d` templates. No new firmware exports are added.

`lap_dot11.h` reads 802.11 frames as `lap_capture_read` returns them
(API 2.7): the MAC header and address roles, management bodies, SSID and
channel elements, the RSN/WPA security suite, deauthentication reason codes,
EAPOL-Key handshake message numbers and whether a PMKID is present (never
its value), randomised addresses, channel/MHz conversion and airtime. Read
only: nothing builds a frame. Used by `apps/wifi_watch` and
`apps/wifi_survey`.

`lap_rid.h` finds a drone's Remote ID in such a frame, sent in a beacon or over
Wi-Fi Aware, and hands on the ASTM F3411 messages. `lap_rid_ad` wraps them as
Bluetooth sends them, so one reader does for both. What a drone says there is
its own word and is not proven. DRONES hears Wi-Fi with it.

`lap_c.c` is the C library calls the board does not offer (`strcspn`, `sscanf`, `isdigit`, `floor` and so on). Nothing to
include but the usual headers: see [C_CALLS.md](../docs/C_CALLS.md).

## The board's own look

`lap_look.h` draws what the drop-down is made of: one-colour marks in line
dots (and your own from a few strokes), the same subjects in twelve standing
bars, and the lying-bar fader with its hit test.

`lap_slide.h` follows the finger: `lap_sheet_*` is a sheet that comes up from
the bottom of the app, `lap_pages_*` pages side by side. The swipe in from the
left edge stays the board's and arrives as `LAP_KEY_BACK`.

`lap_qr.h` makes a code to scan and draws it two modules to a row, with
`qrcodegen.h` (MIT, Project Nayuki) underneath for other shapes.

`lap_edit.h` is a text box with a cursor, word wrap and a keyboard to touch, the
editor of the board's NOTES: see [EDIT.md](../docs/EDIT.md).

`lap_rules.h` lets the board's ROUTINES start on something your app reports and
ask it to do something: see [ROUTINES.md](../docs/ROUTINES.md).

`lap_httpd.h` is a small web server over API 2.17's `lap_tcp_listen`: see
[SERVER.md](../docs/SERVER.md).

The marks, pages, code and text box need nothing newer than API 1.1, so an app that uses them runs
on older boards.

## A chart of what was heard

`lap_chart.h` draws a round chart in line dots with you, or the middle of what
was heard, at its centre. Rings stand at round distances in feet, miles or
metres. `lap_chart_name` puts a name beside its dot on whichever side is free
and answers false when none is, so names never run into each other.
`lap_chart_pass` says how near a mover comes and when. API 1.1 is enough.
Test: `python app-sdk/tests/test_chart.py`.

## Hashes and ciphers

`lap_crypt.h` has SHA-256 (at once or in pieces), HMAC, a compare that takes
the same time for any answer, AES-128 and AES-256 with counter mode and CCM
(a sealed message with a tag), and base64. It needs no permission and no newer
firmware; random bytes come from `lap_random`. Used by `apps/meshtastic`
(channels and direct messages) and `apps/meshlang` (checking a download).
Test: `python app-sdk/tests/test_lap_crypt.py`.

## The rest

`lap_ids.h` names Bluetooth devices from the card: companies, services,
characteristics, appearances, MAC makers, the owner's names and remembered
device names. `lap_ids_fmt.c` is its pure half (file format, UUIDs, name
lines; no lap calls), which the firmware also builds for its own screens
(WARDRIVE, SWEEP, FIND), so both read the same files by the same rules;
`lap_ids.c` is the app engine over `lap_sd_*`.

`lap_blelist.h` keeps a Bluetooth LE device list usable in a busy room: one
row per device (addresses that change merge into the row whose advert has
the same shape: maker, sub-type, services, look, name; public and static
addresses keep their own rows), a kind per row from the advert (tracker,
phone, audio, wearable, beacon, other, unknown), an order that holds still
while the cursor moves or while held, age-out that spares the pick, filters
(named, strong, by kind) and the latest advert kept clean for re-sending.
Caller-owned table, no lap calls. Used by `apps/ble_explorer`.

`lap_loop_init(&loop, 60, 8, lap_millis())` sets 60 updates/second and at most
eight catch-up updates per draw. `lap_loop_advance(&loop, lap_millis(), &alpha)`
returns how many fixed updates to run (each with `dt = 1.0f / loop.hz`); draw
between the previous/current states using `alpha`. Catch-up beyond the budget
is discarded. The rational millisecond accumulator supports rates such as
60 Hz without rounding the step to 16 ms. Millisecond wrap is supported.

Feed focus changes from API 2.3 system events to
`lap_loop_focus(&loop, focused, now_ms, api_major, api_minor)`. The helper
pauses and clears accumulated time on focus loss and resets time on regain.
For targets without API 2.3 events, guard the event adapter with the header's
API version macro; the helper itself ignores focus notifications for versions
before 2.3. Include `lakeshark_app.h` before `lap_loop.h` to enable the
`lap_loop_event(&loop, &event, now_ms)` adapter under `LAP_API_23`; it handles
FOCUS_LOST/GAINED and PAUSE/RESUME without taking events from your queue. Explicit `lap_loop_pause` also supports menus and app hide/show.
There is no implicit event polling or newer runtime import in this library.

`lap_json_read` validates one complete document into caller-provided tokens.
Containers and keys have parent indices; string spans exclude quotes and
preserve escapes. Token exhaustion returns -2; invalid syntax or nesting over
32 returns -1. Duplicate keys remain separate tokens: schema code chooses
whether to reject them. The reader preserves UTF-8/Unicode escape bytes and
does not normalize or decode strings, or validate UTF-8 encoding. `lap_json_string` escapes a string into
a caller-provided writer; `lap_json_raw` appends caller-controlled JSON syntax
or literals. Check every result or the sticky `writer.failed` flag. Validate
the completed document before using it when assembling untrusted fragments.

`lap_csv_next` reads one field at a time, decoding doubled quotes and keeping
commas/newlines inside quoted fields. `end_record` distinguishes a comma from
a record boundary. Empty and trailing fields, CRLF and LF are supported;
unterminated quotes, quotes inside unquoted fields and buffer overflow fail.
The reader position is unchanged on failure. `lap_csv_write` quotes fields as
needed, doubles quotes and appends a comma or CRLF. It leaves the writer
unchanged on capacity failure. Both APIs terminate successful output with NUL.

Run host boundaries/round trips with:

```text
python -m unittest discover -s app-sdk/tests -p test_phase1.py
```

## Where bearings meet

`lap_cross.h` puts bearings taken at several places together: where they meet, and how far off that may be.
For any bearings, true north. Caller-owned memory, no firmware calls. CELL WATCH uses it.
Test: `python app-sdk/tests/test_cross.py`.

## What changed since last time

`lap_visits.h` keeps what was heard at a place, visit by visit: phone cells, access points, beacons,
anything with a number of its own and a level. It says what is new, stronger or weaker than the last time you
stood within 400 m, and what is gone, but only where your `looked()` says somebody listened. A visit is one
line of text to save. Caller-owned memory, no firmware calls. CELL WATCH uses it for SINCE and DIFF.
Test: `python app-sdk/tests/test_visits.py`.

## Raw I/Q tapes

`lap_tape.h` records an RTL-SDR's whole 1.92 MS/s to the card and plays it back
through the same code a live signal takes: four bits a value with a step for
every 2048 pairs (1.94 MB a second), lost samples counted and kept as holes.
`tests/tape.py` reads and writes the same files on the PC.

## Hearing and showing it

`lap_listen.h` keeps a receiver running: say the frequency and the rate, call
`lap_listen_step` once a frame, and it picks a radio that reaches there, opens
it, comes back by itself after a loss and has a word for what is going on.
`lap_listen_pick` is the list of radios. With `LAP_LISTEN_NO_IQ` it takes a
radio whose sound or spectrum the board already makes, for an app that reads no samples.

`lap_fft.h` turns the samples of `lap_rx_read` into a spectrum block by block
and finds a tone between two bins.

`lap_beat.h` says whether something comes and goes in step, 60 times a second or
once, from looks taken at any times. `apps/wifi_energy` knows a microwave oven by
it.

`lap_due.h` takes the times at which something was heard, with its frequency, length and
level, and says who comes again, how often, and when each one is due next. Two sensors
of the same make come out as two senders. A period is only given when chance would not
explain it: in 500 sittings of times at random, once in five minutes up to a hundred a
second, it gave none. BURST uses it.

`lap_polar.h` keeps a level for each direction while something turns, says which way was
strongest, how wide the beam is and how far it is over the back, and draws it round a
point. A level that only flutters gets no direction. CARRIER LEVEL uses it.

`lap_lanes.h` keeps when each sender was heard, for the last 15 minutes and the last
8 hours, and draws it as one row a sender. Time nobody listened stays apart from time
that was quiet. WIFI WATCH shows with it which device was at home when.

`lap_week.h` learns when something is usually there: 28 days of 24 hours, the listened
minutes apart from the quiet ones. From five days on it says of an hour whether it ever
had it before, and which hour is next. SENTRY marks a carrier at a new hour with it.

`lap_press.h` measures one press of a remote from its pulses (shortest pulse, bits, how
often the frame came) and says of two presses whether they carry the same code. It keeps
a fingerprint, never the code. Plain C, the firmware compiles the same file.

`lap_quiet.h` learns how loud each step of a sweep usually is and then says which steps
stand over that, and by how much. The [first radio app](../README.md#write-your-first-radio-app)
has a small example, MIX SCOPE is made of it. Test: `python app-sdk/tests/test_quiet.py`.

`lap_roll.h` calls the roll of anything with an address: who is new here, who is here, who is
away since when, and at which hours of the week each one usually is here. LAN SCAN keeps one for
each network. The drawing is `lap_week.h`. Test: `python app-sdk/tests/test_roll.py`.

`lap_hidkeys.h` turns "ctrl+shift+m" and characters into keyboard reports for `lap_hid_device_send`,
and a report back into its name.

`lap_held.h` keeps what was pressed, when and for how long, and draws it as a tape: a line for each
key, relay or squelch that was used, the last seconds running past, the time held at the right.

`lap_bthome.h` writes and reads BTHome, the sensor format Home Assistant picks out of Bluetooth
advertisements without pairing. `lap_bthome_advert` fills the 31 bytes for `lap_ble_advertise`.

`lap_lay.h` lays packets of one length over each other and says of every byte whether it is always
the same, counts, moves slowly, takes a few values or jumps, how many packets the counter says were
missed, and which bytes are a CRC, a sum or an XOR.

`lap_alive.h` says which channels of a list are alive. Hand it the level of each channel as a scan
goes round; it finds the noise beside every one, tells who is on the air, and keeps how long and at
which hours of the last 14 days each was heard. SCANNER DB is built on it.

`lap_ndef.h` turns what `lap_nfc_next` hands over into words: text, link, Wi-Fi, contact, phone,
mail, place, app, Bluetooth device, up to six records with the bytes each one takes. It also makes
the text, link and Wi-Fi messages for `lap_nfc_write` and names a card by its ATQA and SAK.

`lap_drops.h` is a log of failures: say once a second which part is broken, or none, and it
keeps begin, length and the part to blame for the last 64 drops, and the hours they come at.
NET DIAG is made of it. Test: `python app-sdk/tests/test_drops.py`.

`lap_day.h` writes a day the way the board's owner does: "Oct 23" on a board that uses miles,
"23 Oct" on a metric one. A day is one number, 20261023, so days sort and fit in four bytes.

`lap_stars.h` says what stands in the sky over a place at any time: the sun, the moon with its
phase, 77 bright stars by name and the lines people see between them, and when the sun next
rises or sets. No network and no files. Good to about half a degree; the test checks it against
the board's own sun and the eclipses of 2026. MESHLING's sky is made of it. Test:
`python app-sdk/tests/test_stars.py`.

`lap_paint.h` paints the picture an app gives to `lap_image`: one of the screen's own shape on every
board, bands of sky, discs, lamps whose light adds up, small type, and quiet words that come up as the
picture opens and then for nine seconds of every ten minutes. It writes nothing outside the picture. Up to 65536 pixels the board sends its screen only what changed; above that it sends all of
it every frame. The four screensavers are made of it. Test: `python app-sdk/tests/test_paint.py`.

`lap_fair.h` says whether counts come out evenly (dice, the channels a hopper lands on, the slots
of a schedule), how many it takes before that means anything, and the exact chance of every total
of a set of dice. DICE is made of it. Test: `python app-sdk/tests/test_fair.py`.

`lap_wave.h` draws a sound: how loud from the height, how high from the colour, for any stretch in
any width, and it finds the last sound on a tape. `lap_voices.h` plays up to eight at once, faster,
slower, backwards or round and round, and a new one starts in the frame it is asked for. SOUND BOARD
is made of both. Test: `python app-sdk/tests/test_voices.py`.

`lap_ab.h` answers whether B is better than A and whether the difference is real, for two
antennas, places or settings: readings in, difference and error out, and a verdict (more, less,
the same, or not to be said). Readings that follow each other are not counted as independent.
On made-up readings with 1 dB of scatter it calls a difference that is none in 1 to 6 %. RF LAB
is made of it. Test: `python app-sdk/tests/test_ab.py`.

`lap_when.h` keeps when each of a few things happened since the begin, 64 bytes a thing, and
draws it as one row of the full width, whether that is half a minute or a day. MIX SCOPE and
TAP's pairs use it. Same test.

`lap_trail.h` keeps one number over time in 140 bytes, the largest of each slot, and
folds it when it is full, so a minute and a day both fit the picture. `lap_plot.h`
draws it. BUGHUNT and DETECTOR show with it whether something got louder.
`lap_sky.h` answers for anything that says where it is (a drone, a plane, a boat, a
friend): which way and how high to look, whether it comes nearer, how close it will pass
and when. Every answer has its error, and there is none when the numbers do not carry
one. Plain C, the firmware compiles the same file. DRONES draws its sky with it.

`lap_plot.h` draws numbers in line dots with your own scale on both axes:
points, lines, columns, a trace with holes, a grid.

`lap_cloud.h` counts how often each level was there at each frequency, and draws it in
colours: a carrier is white, the noise green, something that came once stays magenta. Time
spent tuned elsewhere does not count, and tuning on keeps what is still in the span.
`lap_film.h` keeps a whole sitting on one page. Its slots get longer as the hours go by, each
keeps the highest level, so a blip of a moment is still there at the end, and a finger on the
picture gets frequency, time and level back. Both take the lines of `lap_rx_spectrum_read` and
the caller's memory (512 bins with 120 levels: 248 KB, a film of 256 x 240: 60 KB). SPECTRE is
made of them. Test: `python app-sdk/tests/test_cloud.py`.

`lap_pass.h` reads a satellite's pass from its Doppler shift: when it is
nearest, how near, how high, each with its error, half a pass ahead. See
[PASSES.md](../docs/PASSES.md). All four are used by `apps/iridium`.

## Pagers

`lap_pager.h` reads POCSAG 512, 1200, 2400 and FLEX 1600 to 6400 from the samples of
`lap_rx_read` at any rate from 32 kHz up, beside the middle of the stream too, so several of
them read several channels at once:

```c
lap_pager_t *ear = malloc(lap_pager_bytes());                    /* 89 KB */
lap_pager_init(ear, meta.rate_hz, offset_hz, LAP_PAGER_ALL, page, NULL);
lap_pager_iq(ear, iq, pairs);                                    /* page() is called from here */
```

A page says for each letter whether it came through, was put right (`lap_pager_mended`) or
is lost (`LAP_PAGER_LOST`), and `lap_pager_same` lets a repeat of the message fill the gaps.
`lap_pager_signal` has the bits, the frequency error and the counts for a picture. After a
retune start again with `lap_pager_init`, after a gap in the samples call `lap_pager_cut`. One channel at 256 kHz is about
60 million instructions a second on the ESP32-P4, counted and not timed. PAGERS is made of it.
Test: `python app-sdk/tests/test_pager.py`.

## Morse

`lap_cw.h` finds the Morse in a band and reads up to eight stations at once, each at its own
speed, from the samples of `lap_rx_read`:

```c
lap_cw_t *cw = lap_cw_open(meta.rate_hz);        /* 2.4 MB at 48 kHz, 3.6 MB at 250 kHz; an app has 4 MB in all */
lap_cw_feed(cw, iq, pairs);                      /* what was read */
lap_cw_work(cw);                                 /* once a frame */
for (int i = 0; i < LAP_CW_MAX; i++)
    if (cw->st[i].state == LAP_CW_READS) { /* lap_cw_at(&cw->st[i], 0) is its newest letter */ }
```

Each letter has the time and length of its marks and how sure it is, in percent: it is held
against the other letters it could be. `lap_cw_level` gives the level for a picture and
`lap_cw_fist` the lengths the hand really sends. A steady carrier is `LAP_CW_CARRIER`, keying that is no
Morse is `LAP_CW_OTHER`, and neither gives letters. A tone keyed on an FM carrier, as repeaters
send their call, comes out as one station with `tone_hz` and `carrier_hz`.

Made-up signals of 20 wpm, wrong letters by the signal over the noise in 500 Hz: 0.4 % at
+3 dB, 3.5 % at 0 dB, 21 % at -3 dB. With each length off by 18 % at random it is 3 % at +3 dB,
and three stations of forty were not read at all. Fading 10 dB deep: 3 % at +9 dB, 9 % at
+6 dB. Something keyed at random with the lengths of Morse can still come out as letters. It has not been
tried on a recording from the air. Set `cw->most` to hold fewer stations when the time does not
suffice. MORSE is made of it. Test: `python app-sdk/tests/test_cw.py`.

`lap_wide.h` lays slow level sweeps over each other and names the wide signals in them: as wide as Wi-Fi and on one of
its channels, narrower than Wi-Fi, or on none of its channels. A signal's sides count from its own level, so a strong
sender keeps its width. `lap_wide_again` keeps those that come again. DRONES reads the 2.4 GHz band with it: on the test
bench, with made-up signals, it found 10 and 20 MHz video links from -25 to -75 dBm, and none at -85.

`lap_ofdm.h` finds OFDM with 15 kHz between carriers in raw looks of the C6 and says how wide it is and where. Every
symbol begins with a copy of its end, and that copy shows how long the symbol is; Wi-Fi's are 5 to 20 times shorter. LTE
and 5G cells use 15 kHz too, so look where there are none. One look proves nothing, 16 at one place do. DRONES looks for
digital video links at 2.4 GHz with it. On the test bench it found a made-up 10 MHz link in 4 of 10 trials at -9 dB,
8 of 10 at -6 dB and all from -3 dB up, over the noise of a 16 MS/s look. Test: `bench/tests/test_drone_video.c`.

`lap_room.h` tells whether something is in this room or behind the wall: the levels heard
outside held against the levels heard inside. It compares the middle of the readings and
says "not sure" where the difference is no larger than their spread. SWEEP's ROOM CHECK
runs on it.

`lap_spot.h` gives the place of a transmitter that stands still, from how loud it was
along a drive or a walk and where it was not heard. The answer has a radius that holds it
two times of three, both places when the road was straight, and no place at all from too
few hearings. WARDRIVE's WHERE IT STANDS runs on it.

`lap_bits.h` lays the codes of several presses over each other, the pieces of cut frames
too, and counts which bits stay the same. With `lap_press` it tells a fixed code from a
rolling one. SUB-GHZ builds it in.

## Signal analysis

Include `lap_sig.h` to estimate modulation and symbol timing from signed
8-bit I/Q, slice messages, apply line codings, infer shared packet fields
and CRCs, or generate continuous-phase FSK and OOK I/Q. The LoRa test
reports spreading factor and bandwidth. Manual slicing supports four
levels. OOK zeros at either end of a burst are indistinguishable from
quiet without extra framing information.

Use 8-byte-aligned caller scratch of `lap_sig_ws_need(pairs)` bytes
(about 4 bytes per pair plus 80 KiB). Supply separate message, bit and
optional bit-position arrays. Field detection uses 1 KiB scratch and
address discovery uses 2.25 KiB. For multi-step coding, size each
scratch bank for the largest intermediate bit vector. Two steps need
one bank, and longer chains need two. Checksum positions for a shared
format describe the first message and need adjusting for variable tails.

The GPL-3 port follows [Universal Radio Hacker](https://github.com/jopohl/urh)
by Johannes Pohl and contributors. It uses fixed-point discriminators,
an FFT capped at 4096, a short-quiet-edge fallback, and envelope and
phase-cluster checks for noisy captures. Low-deviation FSK uses a
centered phase average. The LoRa check and fractional run fit follow
LakeShark's `lrb_urh.c`. Field inference handles a single shared format
with length, sequence and CRC scoring and participant address swaps.
CRC search tests data starts directly and favors wider checksums before
shorter ones.
