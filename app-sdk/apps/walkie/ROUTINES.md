# Sending on a rule

StarLight can speak when a ROUTINES rule fires, for example a radio report when
the board goes on charge. It works in FM and stays off until you arm it.

## Arm it

Open **SEND** and tap **AUTO**. Pick the radio report or one of the six text
presets, then confirm the frequency and tone. The key shows ARMED, and one tap
turns it off again. Changing the mode, frequency, tone or preset also turns it
off, and so does leaving the app or restarting the board.

## Write the rule

Open StarLight once so ROUTINES knows its actions, then add a rule:

```text
ROUTINE Radio status on charge
WHEN charging
DO app do walkie/report
```

`walkie/p1` to `walkie/p6` speak a preset. A rule can only name one of these
seven actions. Requests that arrive while nothing is armed wait in the inbox
under **SEND**, then **TEXT**.

## What happens when it fires

The app renders the speech, listens for a quiet channel, counts down three
seconds and sends. Any touch or key stops it. A busy channel cancels that send.

- One start a minute and three in ten minutes, kept by the firmware.
- The same phrase is skipped for five minutes.
- A send lasts 12 seconds at most.
- Distress words and the words in your filter are held back. The filter is a
  simple English word list.
- The app uses the microphone only while you hold TX.
