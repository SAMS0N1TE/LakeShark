# WIFI ENERGY

What fills 2.4 GHz where you stand, and which Wi-Fi channel is left alone. Needs an LR2021. It receives only and reads no contents.

A list of networks says who has a name. It does not say who sends a lot, and it knows nothing of Bluetooth, cameras or microwave ovens. WIFI ENERGY measures instead. The LR2021 goes round 33 frequencies between 2402 and 2480 MHz with a 62.5 kHz filter and stays 2 ms on each. The strongest reading of a stay is one look. A look counts as busy when it lies 10 dB (OPTIONS) above the quiet level, which the app measures itself.

**BAND** shows

* the freest of channels 1, 6 and 11. Another channel is named only when it is clearly better than all three. Next to it is the channel the board is connected on.
* how often which strength was read in the last seconds, bright is often. Blue lies below the line and is noise.
* a percentage for every channel: how many of the looks in the last 20 seconds found something in its busiest 5 MHz. It is not the share of time on air, a short burst makes a whole look busy.
* who it is, with the last 15 minutes of each beside it, and the whole band over that time.

**HOURS** keeps the average of every channel by hour of day, so a week shows which one is calm in the evening.

## How senders are told apart

| shown | when |
|---|---|
| WI-FI 6 | the board's own scan heard a network there, and its 20 MHz are busy. Of overlapping networks the strongest is named. |
| MICROWAVE 60 | energy goes on and off with the mains, 60 or 50 times a second, over at least 5 frequencies in the upper band. Usually named within 5 seconds. |
| BLUETOOTH LE | 2402, 2426 and 2480 MHz stand out from the frequencies beside them |
| HOPPING | a little everywhere, nowhere much, where no network is |
| CONSTANT | no look in 20 seconds found it quiet, and it is no full network |
| UNKNOWN | something is there and none of the above fits |

The board's search for networks calls on every channel, so readings are left out while it runs (every five minutes). When the board itself is on Wi-Fi, its own traffic is measured with the rest.

HOLD gives the receiver back and keeps the page. A tap on the band, the arrow keys or , and . choose a channel. NOTE writes the page to NOTES. ROUTINES can start on `oven`, `constant` and `unknown`.

## For a computer

While the app is open, send `tui key q` over serial for one ASCII record of the chosen channel from the last whole round:

    wifi_energy src=LR2021 state=LIVE sweep=812 drops=0 ch=6 db10=-612 reads=48 t_us=93211822 width_us=41

`sweep` counts whole rounds, `drops` the reports lost since the app was opened, `db10` is the peak in tenths of a dBm, `reads` the readings in the look, `t_us` the board time at the end of the winning reading and `width_us` how long that took, 0 when the firmware does not say. `sweep=0` means no round is complete yet. Asking again can give the same round.

Build it with `python -B app-sdk/lap.py build app-sdk/apps/wifi_energy -o wifi_energy.lap`. The sums are in `energy.c` and have a test in `bench/tests/test_wifi_energy_app.c`.
