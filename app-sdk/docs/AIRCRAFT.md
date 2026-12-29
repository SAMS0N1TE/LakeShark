# Aircraft: one row, four receivers (API 1.2 and 2.22)

The board keeps one row for each aircraft, up to 64, however many receivers hear
it. ADS-B on 1090 MHz and UAT on 978 MHz carry its 24-bit address. VDL2 carries
the address too, and ACARS only the tail number: a US tail number can be turned
into its address, any other joins the row that already has that tail. A flight
number alone never joins two rows.

| Call | API | What it gives |
|---|---|---|
| `lap_aircraft(out, max)` | 1.2 | callsign, position, height, speed, squawk, range, nearest first |
| `lap_aircraft_track(icao, ...)` | 1.2 | where it was, up to 48 points, oldest first |
| `lap_aircraft_heard(icao, &h)` | 2.22 | which links hear it, how far to trust the position, level, tail and flight number |

No capability is needed. The aircraft are there while the board's own receiver
runs, in ADS-B or in the background; an app does not start it with these calls.
While ADS-B plays a log back, all three answer nothing: a log is not the sky now.

## What to make of a position

- `place` is `LAP_AIR_AGREED` when two reports in a row fit together: the
  aircraft can have flown from one to the other in that time. With
  `LAP_AIR_ONE_REPORT` nothing bears it out yet. A single wrong report far away
  is not taken at all and counts in `refused`.
- `LAP_AIR_COARSE` comes from a VDL2 message and is good to about 3 miles. Draw
  it as an area. A report from 1090 or UAT replaces it at once.
- `accuracy_m` is what the aircraft says of its own navigation: it lies within
  that many metres nearly always. It says nothing about somebody who sends made-up
  positions, and 0 means it did not say.
- `rate10` counts tenths of a message per second across 1090 and UAT. A value of 0 means there is no recent estimate.
- `level_db10` is the received level, smoothed. A radio that knows its input
  level gives dBm (`level_unit` 1), an RTL-SDR dB below full scale (2). Do not
  compare the two.

## Whether it is still there

`age_ms[LAP_AIR_1090]` and the others say when each link last heard it. An
aircraft known only from ACARS or VDL2 speaks every few minutes, so its row stays
for ten times as long as one from 1090. Look at the age of the link before
calling an aircraft gone, and at `pos_age_ms` before drawing it.

`tail` is what the aircraft sent, or for a US address the number counted from it.
An address does not say the tail number anywhere else, and then it is empty.
[CALLS.md](CALLS.md#how-an-aircraft-is-heard-api-222) has a short program.

## MAP positions (API 2.22)

With the radio RX grant, call `lap_air_picture(fixes, 96)` on an array of 96
`lap_air_fix_t` rows. The result is a count or a negative I/O error. Smaller
arrays work too. Aircraft come first. The position source and age belong
to the last accepted fix, even if a newer identity message arrived. Pair
the key with the source when matching drone rows. Separate radios may report
the same drone. Rows expire after two minutes and replay returns no rows.
The call leaves receiver selection to the user.
