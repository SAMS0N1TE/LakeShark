# StarLight hands-free reports

## Use the TTS panel

- TX starts enabled. **TX control → RX only** disables it for this session. In FM, tap **SEND TTS** once. The quiet-channel countdown and the limits below still apply. P25 and the optional FM hold mode require continuous contact with **HOLD TTS**. In DMR, set both IDs and tap **SEND TTS** once to send the prepared clip. Tap **STOP** to cancel.
- **SEND ONCE** in **TTS → MENU → Routines** sends a prepared clip after the destination confirmation, a quiet-channel check and a three-second countdown.
- **ARM REPORT** accepts `walkie/report`. The six named preset buttons on the AUTO page accept one corresponding named preset. Confirm the displayed TX frequency and CTCSS code. Arming alone sends nothing.
- **OFF** replaces AUTO while armed. Tap anywhere during the countdown or automatic transmission to cancel and disarm. A keyboard key also stops it. The app must stay open. Leaving StarLight, changing the link or destination, or changing the armed preset text disarms it. There is no time limit on an armed routine. An idle session can stay armed until you tap OFF. An interrupted send, busy-channel check failure or loss of the approved route can still disarm it. Restarting the board or closing the app clears consent.
- **CENSOR** accepts a space-separated list of extra English words, 3–20 letters each, up to 80 bytes total. Submit a blank list to clear the additions. These settings stay on this card. Built-in English profanity and selected slurs are still filtered. The local voice says “beep” for matches. The draft shows what the voice will say. Manually held microphone audio is never transcribed or filtered.
- **INBOX** still receives other unarmed requests. Tap to load the newest valid one within a minute. An explicitly armed matching action can replace the active draft. Save work before arming.

## Hook up ROUTINES

Open StarLight once to register the seven actions through the SDK's lap_rules.h. Add a rule in ROUTINES and enable it when wanted. Here is an example using the existing internal app ID.

```text
ROUTINE Radio status on charge
WHEN charging
DO app do walkie/report
```

Use `walkie/p1` through `walkie/p6` to route a saved line instead. Select the matching arm option in StarLight. The report describes the receive channel, state and squelch at render time. The TX memory can differ in duplex. The firmware scheduler owns triggers. The card supplies speech, checks and routing. A rule sends a fixed action name only. It cannot supply a frequency, microphone input or arbitrary text.

## Limits

- One automatic start per 60 seconds and at most three starts per rolling ten minutes per powered device. Firmware keeps this history across app relaunch. A reset clears it and disarms the device. The card also compares the last three phrases ignoring ASCII punctuation, spaces and case and rejects repeats for five minutes during the session. These limits cover SEND ONCE and armed requests together.
- Hands-free speech rejects unsupported non-ASCII text and a short list of distress and emergency phrases. This is a best-effort English word filter. Spelling variations, language and context can produce false positives and misses. Use PLAY to check the rendered clip and avoid sensitive information. Use a dedicated emergency service for distress calls.
- Both grants remain required. Firmware checks foreground ownership, dialog, session, radio, frequency and tone, then encodes from its own clip buffer. Automatic TX has a 12-second ceiling and the existing 150 ms feed watchdog. The firmware requests −9 dBm.
- Stop scan and close open squelch before arming. The channel check uses received carrier evidence independently of CTCSS. In duplex, the USB receiver briefly retunes to the TX channel and then returns before keying. Split reception is interrupted during that check. A quiet check cannot prevent a later collision or detect hidden stations. Busy or stale checks abort the send. No automatic retries.
- Use only on approved frequencies and setups. Frequency presets are tuning data. Use a shielded setup for bench tests. StarLight starts with automatic transmission disarmed.
