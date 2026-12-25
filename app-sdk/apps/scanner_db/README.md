# SCANNER DB

A channel list from the internet is mostly silent where you live. SCANNER DB goes round the list all the time and finds out which channels are really used.

The first line says how many are alive. The picture shows every channel by frequency, with a mark for the strongest it was in the last minute. Below it are the channels on the air, then the ones heard last, then those never heard, each with a line of its last few minutes. Tap one for its level over five minutes and the hours it was heard over 14 days.

KEEP gives SCAN only the living channels, and the ones you marked with PIN. The list from before is saved as the bank `scan-before` and comes back with KEEP, SCAN ALL AGAIN. This works for lists of up to 64 channels. Longer ones can be saved as the bank `alive`.

LIST switches to the common US channels: weather, FRS/GMRS, MURS, marine and air calling. The weather transmitters never stop, so one of them shows quickly whether the antenna works. ADD puts the living ones into SCAN's list.

WATCH goes on after you leave the app, which is the way to learn a list over a few days. The radio is shared with the mesh in short gaps.

It needs an LR2021 or an SX1262 and measures levels only, it does not play the channels. A channel counts as on the air 8 dB above the noise beside it. The first 512 channels of a list are used, without the locked-out ones.

`lib/lap_alive.h` has the noise, the hours and the 14 days for your own apps.
