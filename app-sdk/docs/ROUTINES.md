# Your app in ROUTINES, and the .lsr language

ROUTINES runs the user's own rules on the board: when this happens, do that.
An app can take part in two ways, with `lib/lap_rules.h`:

- it **reports** something, and a rule starts on it
- it **does** something when a rule asks

Example: `apps/timer`. It needs API 2.5 for the calls, a firmware with
ROUTINES for the rules, and no capability of its own. The library is a header
on the topics of [SYSTEM_SERVICES.md](SYSTEM_SERVICES.md). It adds no firmware
call.

```c
#include "lap_rules.h"

static void tick(void)
{
    char word[LAP_RULE_WORD];
    while (lap_rule_next(word))                         /* a rule asks */
        if (!strcmp(word, "start")) start();
    if (time_is_up()) lap_rule_says("done", "Tea is ready");
}
static void enter(void)
{
    lap_rule_offer("done", "The timer is up", LAP_RULE_SAYS);
    lap_rule_offer("start", "Start the timer", LAP_RULE_DOES);
    lap_rule_listen();
    lap_service_start(&(lap_service_t){ .tick = tick, .period_ms = 200 });
}
```

With the app id `timer` a user can now write, or tap together:

```
ROUTINE Tea
WHEN app says timer/done
DO alert "The tea is ready"

ROUTINE Brew on the charger
WHEN charging
DO app do timer/start
```

| Call | Does |
|---|---|
| `lap_rule_offer(word, label, kind)` | lists the word in the rule editor. `LAP_RULE_SAYS` or `LAP_RULE_DOES` |
| `lap_rule_says(word, text)` | it happened now. `text` is what the history shows |
| `lap_rule_listen()` | rules may ask this app from now on |
| `lap_rule_next(word)` | the next thing a rule asks for |
| `lap_rule_asks(message, word)` | the same for an app that reads its own topics with `lap_ipc_next` |

## Good to know

- Words are letters, digits, `_ - .`, up to 23. Labels show 31 letters.
- Offer the words each time the app opens. The board keeps 24 of them until it restarts.
- `lap_rule_says` returns above 0 when ROUTINES took it, 0 when it is not loaded.
- 8 messages a second for each app, the offers included. More are refused.
- A rule reaches an app that is open or runs a service. If it does neither, the
  step is marked failed and the history says the app is not running.
- Up to 8 requests wait for the app. Read them in the service tick.
- Only ROUTINES can ask: `lap_rule_next` skips the same topic from other apps.
- Do what is asked, or nothing. Do not transmit because a rule asked, unless
  the user allowed that in your app.

## Try it on the PC

`rules` puts ROUTINES on the simulated board, `rule=start` asks the app:

```
LAPSIM=timer LAPSIM_SCRIPT="5:rules;20:rule=start" lssim lap -A 100 -f 100
```

It prints what the rules heard and whether the app took the request.

## The .lsr language

One rule is one text file, `/routines/name.lsr` on the card. One thing on a
line. Keywords in any case, `#` starts a note.

```
ROUTINE name                  first line, up to 32 letters
WHEN trigger                  one
IF [not] condition            any number, all must hold
DO step                       up to 8
ELSE                          the DO lines under it run when an IF says no
ON EXIT                       the DO lines under it run when the trigger ends
COOLDOWN 30m                  rest after a run
HOURS 08:00..22:00            only then
RADIO ask|take|wait|skip      when a step wants the screen and you use another app
ENABLED yes|no
```

`[ ]` may be left out. `C` can be a condition too, `E` has an end, so ON EXIT works.

| WHEN | | |
|---|---|---|
| `ble seen "name" [rssi > -70] [for 30s]` | | E |
| `ble gone "name" [for 2m]` | | |
| `wifi seen "name" [rssi > -70]` | | E |
| `wifi gone "name" [for 2m]` | | |
| `wifi joined "name"` | C | E |
| `gps enter place` | | E |
| `gps exit place` | | |
| `gps moved 5mi` | | |
| `gps speed > 40mph` | C | E |
| `time at 07:30` | | |
| `time every 15m` | | |
| `time between 22:00..06:00` | C | E |
| `boot` | | |
| `battery below 20%`, `battery above 80%`, `charging`, `card in`, `card free below 10%` | C | E |
| `detect camera bodycam flock axon tracker drone police [for 10m] [moving]` | | E |
| `p25 talkgroup 1201`, `p25 emergency` | | |
| `page contains "words"` | | |
| `aircraft within 3mi [below 2000ft] [of place]`, `aircraft squawk 7700` | | E |
| `mesh message contains "words"`, `mesh heard "node" [after 1h]` | | |
| `weather alert [with "words"]` | | |
| `pressure falls 2mb in 3h` | C | E |
| `app says app/word` | | |
| `routine "name" fired` | | |

A device is a name in quotes (`*` stands for anything), an address like
`1A:2B:3C:4D:5E:6F`, or for Bluetooth and Wi-Fi a kind such as `tracker`.

| IF only | DO |
|---|---|
| `inside place` | `notify "words"`, `alert "words" [vibrate]`, `beep` |
| `wifi visible "name"`, `ble near "name"` | `log name` |
| `day mon tue wed` | `open app`, `home` |
| `app is app` | `p25 profile file.txt` |
| `var name is on` | `sweep start tracker drone`, `sweep stop` |
| | `wait 30s`, `var name on`, `run "name"` |
| | `app do app/word` |

Limits: 32 rules, 16 lines and 2 KB each, 63 letters in quotes. A line that
cannot be read is named with its number and the reason, and only that rule
stays off. There is no step that transmits.

An app that wants to bring ready made rules can put `.lsr` files next to its
own for the user to copy to `/routines`.
