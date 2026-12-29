# StarLight

StarLight is a LakeShark app for the T-Display P4. It receives narrowband FM on
LR2021 and SX1262 boards with StarLight firmware. It starts in Native mode on
the onboard radio with receive audio on, squelch at 3 and the board's current
volume. Use **Mute audio** or **Unmute RX** in the menu to control playback.
Select **Radio link → AUTO** to receive on a supported USB SDR when one is
attached. Choose a CTCSS tone if needed.

Tap the active A or B frequency or open **Frequency** in the pull-up menu.
Enter MHz, for example `446.075`, then tap **Tune**. The keypad accepts
three whole digits and up to five decimal places on a 250 Hz grid within the
receiver's range. Exact PMR446 and FRS entries select their preset. Other
entries put that line in VFO mode. The arrows step by 25 kHz by default.
Use **VFO step** in the pull-up menu to change the step for that line.
A and B keep separate frequencies and step sizes during the session.
Choosing a channel or starting a scan returns to that line's preset plan.
In Duplex mode, the other line sets the transmit frequency.

On LR2021 in analog FM, open **Radio controls → FM TX power** to switch
between −9 dBm and 0 dBm. The app starts at −9 dBm. Switching power disarms
any speech routine. The setting applies to microphone and prepared speech.
The display shows requested power. The 0 dBm setting needs firmware that
supports the LR voice power option.

The signal graph in **DATA** keeps the recent trace across brief interruptions
on the same channel and shows a break where samples are missing.

On the **Voice** panel, hold **TX** to speak and release it to return to
receive. Open the pull-up menu for radio controls, display settings and the
mixer. P25 mode handles clear conventional Phase 1 C4FM voice. The board
microphone and radio grants are required for microphone transmission.
Transmit only where you are authorized to do so.

For clear conventional DMR voice, pull up the menu and choose **RX mode**
then **DMR RX**. The receiver initially accepts any color code, slot and
destination. Use the same menu to narrow the selection. Enter a destination
of **0** to accept all talkgroups and individual destinations again. On a
mobile signal without slot identification, the first slot heard is treated
as slot 1. For simplex hotspots that use base station sync without a slot
announcement (CACH), leave the slot set to **Any**. The receiver tracks
that call as relative slot 1. An explicit slot filter on a base station
signal requires a valid slot announcement.

Install the matching firmware, voice module and card together. In **DATA**
you can check the received IDs and watch sync, voice, audio and error counters.

### DMR simplex voice on the T-Displays

Select **Native**, tune the active line, choose **DMR RX** and switch to
**Voice**. Tap **DMR TX** to set your radio ID and the target ID (1 through
16777215), group or individual call, color code (0–15) and requested power
(−9 to +22 dBm in 1 dB steps). Power starts at −9 dBm. The board applies
its normal airtime and temperature checks. Delay is the measured time in
microseconds between the transmit command and first chip (0–800). The
default of 0 is uncalibrated. TX settings are separate from RX filters.

Hold **TX** to speak. Wait for **TALK NOW**, then release to finish.
The mic closes on release while the radio finishes the superframe and sends
the terminator. A short tap during startup cancels. Back cancels an active
call. The same 30-second watchdog applies as for FM.

On **TTS**, prepare and preview a phrase of up to ten seconds, tap **DMR TTS**,
then **Send once**. Check the destination, frequency and power before
confirming. **STOP** or Back cancels.

This development path uses unsynchronized mobile simplex with a local first
slot. Leave the RX slot filter on **Any** when the peer does not announce
slots. Repeater access and synchronized two-slot transmission need external
timing. Use a conducted, attenuated test setup for RF measurements. Check
launch delay, power, occupied bandwidth and speech on an independent radio.

On the **TTS** panel in FM or P25 mode, prepare or preview a message, then tap **SEND TTS** to
transmit it once. Tap **STOP** to cancel playback over the radio. Tap **MIC**
to open the Voice panel. The pull-up menu contains the radio check, channel
report, inbox, preset management and [hands-free reports](ROUTINES.md).

The app builds with the LakeShark SDK as `walkie`. `test_star_card` runs the
analog app with synthetic LR, SX and USB input. `test_star_p25` covers the codec
and digital app controls with generated samples.
