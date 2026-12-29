# ROUTINES

ROUTINES runs your own rules: **when** this happens, **do** that. Arrive at a
place and turn SWEEP on. Get a warning when a tracker stays with you. Load a
P25 profile when you are home.

Open **HOME > SYSTEM > ROUTINES**.

- Everything is off until you turn it on, twice: the rule, and routines as a whole.
- No step of a rule transmits by itself. A rule can start an app or hand it a word, and that app may send.
- Bluetooth, Wi-Fi scans and GPS run only while a rule that is on needs them.

## Start in one minute

1. Open ROUTINES. **READY TO USE** has twenty rules, each with what it waits for and what it does. **NEW** has them too.
2. Tap one. It opens as a picture, and nothing is kept yet. Tap any part to change it.
3. Press **SWITCH ON**. If routines as a whole are off, choose **Turn them on**.

RUN NOW does the steps once, right away, so you can see and hear what they do.

## Read the picture

A rule is drawn from top to bottom: the trigger, the conditions, the steps.

- A wire of `:` is waiting. A wire of `#` in color is the way the last run really went.
- Next to each condition is what it says now, and what it said at the last run.
- **IF NOT, DO** steps run when a condition says no.
- **WHEN IT IS OVER** steps run when the trigger ends, for example when you leave the place.
- Tap the line under the name to see every run and why others were held back.

## Change a part

Tap a line to open it. Each part of the sentence is a key: tap it to choose a
device, a place, an app, a time or a distance. **SOMETHING ELSE** swaps the
whole line for another trigger, condition or step.

Changes are kept as soon as the rule makes sense. Until then the old one stays
in use and the page says what is missing. **UNDO** goes back to how the rule
was when you opened it.

## What the ready rules need

| Rule | Has to hear | Runs while |
|---|---|---|
| Tracker follows, keys stay home, keys lost | Bluetooth, GPS | always |
| Cameras at a place | GPS, then SWEEP uses Bluetooth and Wi-Fi | always |
| Bodycams and police gear, a drone is near | Bluetooth, Wi-Fi | always |
| P25 profile on my Wi-Fi | Wi-Fi, and a receiver plus the profile on the card | always |
| Battery is low, plug it in tonight | the battery | always |
| Battery on a drive | GPS, the battery | always |
| Night switch | the clock | always |
| Card is nearly full | a card | always |
| A friend is back, help on the mesh | the LoRa radio | the mesh is running |
| A plane is close, a low plane | a 1090 MHz receiver, GPS | ADS-B is open |
| A talkgroup talks | a receiver | P25 is open |
| A word in a page | a receiver | FM is on a pager channel |
| Storm warnings | a receiver | FM is on the weather channel |
| Air pressure falls | a receiver, and weather stations on APRS nearby | FM is on APRS |

"Always" means with any screen up. Bluetooth and Wi-Fi rules wait while an open app has
those radios, and GPS rules wait for a fix. One receiver runs one app at a time, so a page
rule and a weather rule take turns with FM.

## Places

**PLACES** on the first page keeps up to 24 spots under a name. **ADD HERE**
saves where you stand. Tap a place to change its size, move it or delete it.

## Did it work, and why not

**HISTORY** lists each run and each time a rule was held back, with the reason:
a condition said no, it was resting, it was outside its hours, or a step failed.
Below that, **NOT YET** lists each rule that has not happened, with what it
waits for now ("battery is 25%") or what it cannot hear ("Aircraft rules need
ADS-B open"). The same reason is on its card in the list.

**DRY RUN** plays today back against the rule and shows when it would have run.
Nothing is really done. It also shows how much of the day Bluetooth, Wi-Fi and
GPS were really on, because a rule cannot match what nobody heard. The day is
logged only while routines are on.

## What a rule can wait for

| Trigger | Written as |
|---|---|
| A Bluetooth device comes near, or goes away | `ble seen "My Keys"`, `ble gone "My Keys" for 2m` |
| A Wi-Fi network comes in range, or goes away | `wifi seen "HOMENET"`, `wifi gone "HOMENET"` |
| The board joins a network | `wifi joined "HOMENET"` |
| You arrive, leave, or travel | `gps enter home`, `gps exit home`, `gps moved 5mi`, `gps speed > 70mph` |
| A time | `time at 07:30`, `time every 15m`, `time between 22:00..06:00` |
| The board starts | `boot` |
| Battery, charger, card | `battery below 20%`, `battery above 80%`, `charging`, `card in`, `card free below 10%` |
| A camera, body camera, tracker, drone | `detect camera flock`, `detect tracker for 10m moving` |
| P25 | `p25 talkgroup 1201`, `p25 emergency` |
| A page or a mesh message | `page contains "FIRE"`, `mesh message contains "help"` |
| A mesh node is heard again after a silence | `mesh heard "Sam" after 1h` |
| An aircraft | `aircraft within 3mi`, `aircraft within 2mi below 2000ft`, `aircraft within 5mi of lake` (one of your places), `aircraft squawk 7700` |
| A weather radio alert | `weather alert`, `weather alert with "Warning"` |
| Falling air pressure | `pressure falls 2mb in 3h` |
| An app of yours | `app says timer/done` |
| Another rule | `routine "Night" fired` |

Good to know:

- A device is **seen** after two hits at least a second apart, so one stray
  packet does not set a rule off.
- A device is **gone** only after the radio has listened that long without
  hearing it. If Bluetooth was off, that time does not count.
- P25, page and aircraft rules hear only what the open app decodes. Aircraft
  rules need ADS-B open, P25 rules need P25 open.
- Weather alerts are heard while FM is on the weather channel, and follow the
  county you set there. The board has no pressure sensor: the pressure comes
  from the weather stations FM hears on APRS, and one station is followed. One
  receiver cannot do both at once.
- Heights are above the sea, as the aircraft sends them. An aircraft that does
  not send its height never counts as low.
- Mesh rules need the mesh running. A node that was never heard since the
  board started counts as silent since then.
- Many phones and tags change their address. Use a name when a device has one.
- Finds are the same hints SWEEP gives. They can be wrong.

## What it can check first

`inside home`, `wifi visible "HOMENET"`, `ble near "My Keys"`, `day mon tue`,
`time between 08:00..17:00`, `battery above 30%`, `charging`, `card in`,
`card free below 10%`, `pressure falls 2mb in 3h`, `app is fm`, `var night is on`. Put `not` in front for the opposite.

When something is not known, such as a place without a GPS fix, the rule does
not run and HISTORY says so.

## What it can do

| Step | Written as |
|---|---|
| Show a banner | `notify "Look up"` |
| Banner with sound, and vibration | `alert "Look up" vibrate` |
| One short sound | `beep` |
| Add a line to a log | `log trackers` |
| Open an app, or go to HOME | `open adsb`, `home` |
| Load a P25 profile | `p25 profile p25_profile_home.txt` |
| Turn SWEEP on or off | `sweep start tracker drone`, `sweep stop` |
| Wait | `wait 30s` |
| Keep a switch of your own | `var night on` |
| Run another rule's steps | `run "Night"` |
| Ask an app of yours | `app do timer/start` |

`open`, `home` and `p25 profile` change what is on the screen. If you are using
another app, the **RADIO** line decides: `ask` shows a question, `take` goes
ahead, `wait` holds it until you are back on HOME, `skip` leaves it.

## Rules are files

Each rule is a small text file in `/routines` on the card, ending in `.lsr`.
You can write them on a computer. Without a card they are kept on the board.

```
ROUTINE Something follows me
# The same tag for ten minutes while you travel
WHEN detect tracker for 10m moving
IF not inside home
DO alert "A tracker has been with you 10 min" vibrate
DO log trackers
COOLDOWN 30m
```

- `ROUTINE`, `WHEN` and at least one `DO` are needed. The order is ROUTINE,
  WHEN, IF, DO, ELSE, ON EXIT, then the settings.
- `COOLDOWN 30m` rests after a run. `HOURS 08:00..22:00` limits the time of
  day. `RADIO ask` is described above. `ENABLED no` keeps the rule switched off.
- Units: `s m h` for time, `m km mi ft` for distance, `mph km/h kn` for speed,
  `ft m` for height, `mb` for air pressure.
- A mistake is shown on the list with its line number and a plain reason. The
  rest of your rules keep running.
- Up to 32 rules, 2 KB each. Twenty examples are in [data/routines](../../data/routines).

Other files in `/routines`: `places.txt`, `logs/` with your logs, and `day/`
with the log the dry run uses. The day log has what the rules heard and where
you were. The last three days are kept, on the card only.

## From the console

```
routine example 1            add a ready rule
routine list                 every rule, its state and last run
routine on 1                 switch rule 1 on
routine on                   run all rules that are switched on
routine show 1               the rule, with what each line says now
routine fire 1               do its steps once
routine dry 1                what it would have done today
routine log                  the history
routine place home here 800m keep this spot
routine new "ROUTINE Hello | WHEN time every 1m | DO notify 'Hi'"
routine off                  stop them all
```

## More

- [SWEEP](SWEEP.md)
- [P25](P25.md)
- [Controls and navigation](../UI_CONTROLS.md)
- [All apps](README.md)

## Apps in your rules

An app can offer things a rule can wait for and things a rule can ask it to
do. They are listed under **Another app reports something** and **Ask an open
app to do something** once the app was opened. The app has to be open or
running in the background, a rule does not start it. TIMER is an example:

```
ROUTINE Tea
WHEN app says timer/done
DO alert "The tea is ready"
```

For making such an app see [app-sdk/docs/ROUTINES.md](../../app-sdk/docs/ROUTINES.md).
