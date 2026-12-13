# Node apps and the SD card

## SD card

- Any FAT32 or exFAT card. It sits on the radio's SPI bus (CS on IO10).
- Every line the node sends goes to `/node/NNNN.log`, one file per power-on:
  - each line starts with seconds since boot and the GPS UTC time;
  - the first line has the GPS date.
- With a GPS fix, wardrive Wi-Fi and BLE lines also go to `/node/NNNN_wigle.csv`. It uses the WiGLE 1.4 format and can be uploaded as it is.
- Lines wait in PSRAM (1 MB) and reach the card only when no radio job (watch, survey, census) has run for 2 s:
  - the card's clock would land in what the radio hears;
  - a census holds the bus in 30 s sessions.
- A job's lines are written when it stops. Wardrive writes as it goes.
- HOME menu, SD LOG: on / off. The setting is kept across power-offs.

| Command | What it does |
|---|---|
| `sd` | state, card size, free space, session, bytes queued / written / dropped |
| `sd on` / `sd off` | logging on or off |
| `sd flush` | write now (after the job, if one runs) |
| `sd ls [dir]` | list `/node` or another folder (not during a radio job) |
| `sd cat FILE [LINE]` | 40 lines from LINE; the answer says `more N` or `end N` (not during a radio job) |

- `/node/pins.txt`: the pin map (fw 0.12.0). It has one `role pin` per line, for the parts on the P5 header. The node writes it when it is missing and reads it at boot and on `pins load`. SDK.md, "Pins by role", has the roles and rules.

## Apps

- An app is a text file in `/apps` on the card, named `NAME.nap`.
- Or a native app, `NAME.elf`: C code built against the node SDK, with its own screen and radio job. SDK.md covers those. The rest of this page is about `.nap` apps.
- The APPS tab lists the apps:
  - up / down picks one;
  - OK or MENU opens its rows;
  - OK runs a row.
- A first card gets FOBS, GMRS and BANDS to start from. Copies are in `apps/`.

```
# comment
name FOBS
info fobs, remotes, bells
row 433.92 = census 433.92
row HUNT 433+315 = census 433.92; wait 30; census 315; wait 30; loop
```

- `name`: up to 15 characters. Without one, the file name is used.
- `info`: one line, shown under the list.
- `row LABEL = steps`: up to 8 rows. Steps are separated by `;`:
  - any node command: `watch`, `survey`, `census`, `wd on`, `wd off`, `note TEXT`, `screen NAME`, `stop`;
  - `wait N`: N seconds, decimals allowed;
  - `loop`: back to the first step;
  - `end`: the row ends.
  - `ask NAME`: the row waits for a number from the stick (see below);
  - `dial NAME VALUE`: a starting value for a dial (FREQ in MHz);
  - `{FREQ}`, `{THRESH}`, `{LEVEL}`, `{OLED}`: the dial's value when the step runs (FREQ in MHz).
- One row runs at a time. Starting another row ends the first one.
- A person starting or stopping a job ends the row: a menu preset, STOP, ALT held, or the P4.
- Rows run from memory, so the card is not touched while they run.

### Rows that ask the stick

```
name TUNE
info stick picks the frequency
row CENSUS = ask FREQ; census {FREQ} thr={THRESH}
row GMRS = dial FREQ 462.5625; ask FREQ; watch {FREQ}
```

- `ask FREQ` opens the FREQ dial on the OLED with the app's name on top:
  - lean the stick to run the number, circle it to click it like a knob;
  - X / B step it without the stick, A / Y pick the digit;
  - OK goes on with that number; MENU or ALT ends the row.
- The NODE app on the P4 shows WAITS ON THE STICK with the live value. There, `-` / `+` step it and GO sends it.
- From a console: `pad nudge N` steps it, `pad set [value]` answers.
- TUNE is on a fresh card, and in `apps/TUNE.nap`.

### Install

- Copy the `.nap` file to `/apps` on the card, then MENU on the APPS tab, then RELOAD APPS (or `app reload`).
- Or over USB, with no radio job running:

      python apps/nap_put.py COMx apps/FOBS.nap

| Command | What it does |
|---|---|
| `app` / `app ls` | the apps: index, name, rows, info |
| `app rows NAME` | its rows and steps |
| `app run NAME [ROW]` | run a row (index or one-word label) |
| `app stop` | end the row and its job |
| `app reload` | read `/apps` again |
| `app put NAME` | the next lines, up to a single `.`, become `/apps/NAME.nap` |
| `app rm NAME` | delete it (`.nap`) |
| `app open\|close\|do\|info\|putb` | native apps: SDK.md |

Lines: `AP run NAME ROW` when a row starts; `AP ask NAME DIAL` while it waits on the stick, `AP got NAME DIAL VALUE` when answered; `AP done NAME` or `AP stopped NAME` when it ends.
