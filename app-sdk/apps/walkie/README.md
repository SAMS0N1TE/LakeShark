# StarLight

StarLight turns a T-Display P4 into a two-way voice radio. It works on the
LR2021 and the SX1262 board, and the two talk to each other in every mode.

| Mode | What it is | Talks to |
| --- | --- | --- |
| FM | Narrowband FM with CTCSS and DCS | Any analog handheld |
| P25 | P25 Phase 1, clear, conventional | P25 radios |
| DMR | DMR simplex, clear | DMR radios |
| FLRC | 260 kbit/s packet voice, the clearest | StarLight |
| GFSK | 100 kbit/s packet voice | StarLight |
| LORA | LoRa packet voice, the longest reach | StarLight |

A board without one of these radios, such as the CoreP4X, listens to FM, P25
and DMR through an RTL-SDR. TX is locked there.

It needs LakeShark 3.7.1 with the matching firmware and voice module. An older
build shows "Firmware update needed".

## The screen

The glass shows line A and line B. Tap a line to use it. Under it is a live
picture of the signal or the call. The arrows beside **SEND TTS** change the
channel.

**TX** has its own row under the picture: hold it to talk and let go to listen.
It works the same way in all six modes.

The dial is the wheel under the channel keys. Swipe it left or right and
it clicks into the nearest mode, or tap a segment to turn it to the middle. The
motor ticks as each mode comes to the front, and the chosen one is filled with
its color. Each segment draws what its mode puts on the air.

**SEND TTS** speaks the message named on the key with one tap, in every mode. Tap
it again to stop.

**TTS LIST** beside it opens your messages. Tap one to send it. Tap **EDIT** or
**PLAY** first to change a message or hear it on the speaker instead. **TYPE**
writes a new one.

The four keys at the bottom are for listening: **SCAN**, squelch (or whose calls
to play), **REPLAY** of the last call, and **VOL**. VOL brings up the touch sliders
for the speaker, the microphone and the RF gain, with mute and AGC beside them.
On a square screen the fourth key is the live picture.

Swipe up from the bottom for the settings. There are four pages, and a setting
that goes up and down has [-] and [+]. The menu stays open while you change
things. Push it down to close it.

- **TUNE**: channel, frequency, channel plan, step, tone (NAC in P25, color code
  in DMR, group in the packet modes) and scan.
- **HEAR**: volume, RF gain, squelch or whose calls to play, replay of the last call,
  pause, and the USB receiver.
- **SEND**: power, microphone level, text, your ID, who to call, split, DMR
  timing, routines and a transmit lock.
- **VIEW**: spectrum, sound wave, call details or band, and how they look.

On a keyboard, 1 to 6 pick a mode and C H S V open the four settings pages. There
a number or up and down pick a row, and left and right change it. T sends the
text, L opens the message list, F enters a frequency, M steps the mode, R
replays, Q mutes and Tab swaps A and B.

## A USB receiver as a second pair of ears

Plug in an RTL-SDR and open **HEAR**. **WATCH** steps through:

- **DUAL**: the onboard radio stays on your line and the RTL plays the other.
- **CATCH**: the RTL watches the whole channel plan at once. Any channel that
  opens is played from its first word, because the app keeps the last moment of
  the band in memory.

**RADIO** makes the RTL the main receiver. **BAND** in VIEW shows
every channel in the plan with its level and which one is playing.

## Sending

Power runs from -9 to 22 dBm and starts at 10. A call ends by itself after 30
seconds. Opening the app sends nothing. **LOCK** in SEND keeps the
transmitter off. Transmit only where you are allowed to.

Frequencies are entered in MHz, down to 250 Hz. **SPLIT** sends on the other
line's frequency.

DMR is simplex. Set your ID with **MY ID** and the group or radio with **TO**.
**TIMING** shifts the start of each burst and rarely needs a change.

The six text presets, the radio report, the inbox and the word filter are under
**SEND**, then **TEXT**. [ROUTINES.md](ROUTINES.md) covers sending on a rule.

## Building

`python app-sdk/lsdk.py build app-sdk/apps/walkie`. The host tests are
`test_star_rx`, `test_star_p25`, `test_flrc_fsk`, `test_lr_deviation_stream`
and the `test_dmr_*` set.
