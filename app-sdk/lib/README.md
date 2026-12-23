# Pure app libraries

Include `lap_loop.h`, `lap_json.h` or `lap_csv.h`. `lap.py`, `lsdk` and both
simulator builds compile `app-sdk/lib/*.c` alongside app sources; section GC
discards unused functions. These helpers add **no firmware exports** and use
**no dynamic allocation**, but for `lap_httpd` (its callers' buffers). Project sources may be top-level C or under `src/`.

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

## The board's own look

`lap_look.h` draws what the drop-down is made of: one-colour marks in line
dots (and your own from a few strokes), the same subjects in twelve standing
bars, and the lying-bar fader with its hit test.

`lap_slide.h` follows the finger: `lap_sheet_*` is a sheet that comes up from
the bottom of the app, `lap_pages_*` pages side by side. The swipe in from the
left edge stays the board's and arrives as `LAP_KEY_BACK`.

`lap_qr.h` makes a code to scan and draws it two modules to a row, with
`qrcodegen.h` (MIT, Project Nayuki) underneath for other shapes.

`lap_rules.h` lets the board's ROUTINES start on something your app reports and
ask it to do something: see [ROUTINES.md](../docs/ROUTINES.md).

`lap_httpd.h` is a small web server over API 2.17's `lap_tcp_listen`: see
[SERVER.md](../docs/SERVER.md).

The first three need nothing newer than API 1.1, so an app that uses them runs
on older boards.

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

## Raw I/Q tapes

`lap_tape.h` records an RTL-SDR's whole 1.92 MS/s to the card and plays it back
through the same code a live signal takes: four bits a value with a step for
every 2048 pairs (1.94 MB a second), lost samples counted and kept as holes.
`tests/tape.py` reads and writes the same files on the PC.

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
