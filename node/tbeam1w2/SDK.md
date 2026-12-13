# Native SD apps (node SDK, API 1, fw 0.12.0)

A native app is C code that runs on the node. It lives as one `.elf` file in `/apps` on the SD card, not in the firmware. It costs no flash and no RAM until it is opened. It gets the OLED, the keys and, when it asks, the LR2021 as its own radio job. RF WATCH (DRONES.md) was the first app moved out of the firmware this way.

`.nap` apps (APPS.md) are still there: text rows of node commands. A native app is for when rows of commands are not enough: its own screen, its own loop on the radio, its own detector.

## What is where

| Path | What it is |
|---|---|
| `sdk/include/napp.h` | the SDK: every call an app can make, with what it does |
| `sdk/include/napp_core.h` | the app record (`napp_t`) and the `napp_*` calls; the firmware builds against it too |
| `sdk/napp.py` | builds an app, checks what it calls, and installs it over USB |
| `sdk/apps/hello/` | the smallest app: a screen, a key, a 2.4 GHz sweep, a console command |
| `sdk/apps/pindemo/` | PIN DEMO: an LED, a button, a buzzer and the I2C bus by role, with a `napp.json` manifest |
| `sdk/apps/rfwatch/` | RF WATCH: LakeShark's drone watch on the LR2021 |
| `sdk/apps/bughunt/` | BUG HUNT: LakeShark's tracker and bug sweep (BUGHUNT.md); in the firmware until 0.9.0 |
| `sdk/apps/clock/` | CLOCK: the GPS's time on split flaps (FLIP) or as numbers (DATA) |
| `sdk/apps/gps/` | GPS: the sky (satellites where they are, used or only heard, a signal bar each) and the fix as numbers |
| `sdk/apps/lora/` | LORA SNIFF: any LoRa channel, every frame (RAIN, LOG, a frame's bytes) |
| `sdk/apps/sweep/` | SWEEP: a band's spectrum, 128 looks a pass (SCOPE with peak hold, PEAKS) |
| `sdk/apps/pocsag/` | POCSAG: pagers on the LR2021's FSK stream, the P4's decoder |
| `sdk/apps/wardrive/` | WARDRIVE: the node's Wi-Fi and BLE scan (`wd on`) from its WF/BL/DT lines: SKYLINE, WIFI, BLE, STATS; the node writes the WiGLE CSV |
| `sdk/apps/meshrx/` | MESH RX: Meshtastic and MeshCore on the node's MESH job, from its MS T / MS C lines: SKY (nodes on rings by hops), NODES, LOG |
| `sdk/apps/zigbee/` | ZIGBEE: 802.15.4 on the MESH job's O-QPSK receiver, one channel or walking 11..26: HIVE, NETS, DEVICES |
| `sdk/apps/sensors/` | SENSORS: tyre sensors, weather sensors, meters and 433.92 remotes; the P4's LR433 decoders (rtl_433's) and its OOK/FSK sampler sessions on `napp_lr_*`: LIVE, DEVICES, SESSIONS |
| `sdk/tools/flapfont.py` | makes CLOCK's flap digits (`flapfont.h`) |
| `ui_host/app_render.py` | renders an app's screens on the PC: its sources, the node's drawing code, `ui_host/app_host.c` for the rest of the SDK, and a scene `ui_host/scenes/<app>.c` |
| `main/node_napp.c` | the loader side: open, close, the radio job (JOB_APP), `app putb` |
| `main/node_napp_syms.c` | the names the node exports to apps; `napp.py` reads this file |
| `components/elf_loader/` | Espressif's ELF loader 1.3.5 (Apache-2.0), vendored. Changes: no `cmake_utilities` version define; `esp_elf_map_sym` looks in the data sections before `.text` (fw 0.10.0: `.text`'s size is rounded up to 4, and a `.rodata` that started 2 bytes into that rounding had its first string mapped to the instruction bus, a LoadStoreError on the first byte read) |

## An app

```c
#include "napp.h"

static void draw(uint32_t now) { clear(); header("HELLO", NULL); empty_note("hello", "OK: SOMETHING"); }
static bool key(int k, uint32_t now) { if(k != UI_OK) return false; toast("OK", now); return true; }

static const napp_t APP = {NAPP_API, "HELLO", draw, key};

int napp_main(int argc, char **argv) { napp_register(&APP); return 0; }
```

- `napp_main` runs once, when the app is opened. It calls `napp_register` with a record that lives as long as the app.
- `draw` paints one frame into the 128 x 64 frame buffer.
- `key` gets `UI_*` keys. Return false to let the node handle one: LEFT goes back to the SD APPS list. The app stays open there.
- `tick` runs on every UI pass, whatever is on the screen. RF WATCH uses it for its toasts.
- `radio(stop)` is the app's radio job. `napp_radio_start()` stops any other job and runs it on the radio task. It must return soon after `*stop`. Inside it, `napp_rssi_*` use the LR2021 as an RSSI meter. `job_band(true)` with `job_frame(ms)` keeps the OLED's I2C out of sub-GHz readings. The app screen gets STOP while it runs, and `app stop` ends it.
- `cmd` gets `app do ARGS...` from the console.
- `close` runs before the app is unloaded.
- Threads: `draw`, `key` and `tick` run on the OLED task, `radio` on the radio task, `cmd` on the console task. The node holds a lock around `draw`, `key`, `tick` and `cmd`, but not around `radio`. Data shared with `radio` wants `napp_mutex_*`, or values that are safe to read while they change.

## Build

The compiler is ESP-IDF's `xtensa-esp32s3-elf-gcc`. `napp.py` finds it on PATH or under `C:/Espressif/tools/xtensa-esp-elf/`, or uses `NAPP_CC`.

```
python sdk/napp.py build sdk/apps/rfwatch        # -> sdk/apps/rfwatch/build/RFWATCH.elf
```

- Every `.c` file in the folder is built as one position independent shared object, with `-mlongcalls -Os`, no libc, entry `napp_main` and stripped.
- `NAPP_BUILD` is defined, so shared sources can tell. `dwatch.c` builds on the host for the tests, and on the node with its FreeRTOS or `napp_mutex` lock.
- After linking, `napp.py` lists the names the app calls. It refuses any name that is not in `main/node_napp_syms.c` or in the loader's own libc table (memset, memcpy, strlen, strcmp, malloc, free, printf and others). A wrong name is caught at build time, not on the card.
- Floats use the S3's FPU. Doubles and 64-bit division come from libgcc helpers that the node exports.

## Install and run

- Over USB, no card reader needed:

      python sdk/napp.py put sdk/apps/rfwatch/build/RFWATCH.elf --port COMx --open

  This sends `app putb RFWATCH`, then hex lines of 100 bytes. The node answers each line with `AK <bytes>`, and the tool waits for that before the next. The node's USB input holds only 512 bytes, so an unpaced upload loses lines. Then it writes `/apps/RFWATCH.elf`.
- Or copy the `.elf` file to `/apps` on the card, then RELOAD APPS.
- SD APPS lists native apps with a chip icon, `native app` under them, and OPEN on the one that is loaded. OK opens one straight away.
- Opening a USB serial port resets the board, so an open app is gone after the port is opened again. The file on the card stays.

| Command | What it does |
|---|---|
| `app open NAME` | show the app; the first time, relocate it from the copy in PSRAM (or the card) and run `napp_main` |
| `app close [NAME]` | stop its radio job, run its `close`, unload it (the one on screen without NAME) |
| `app do ARGS...` | the app's `cmd` |
| `app info` | `AN <app or -> api=<n> radio=on\|off setups_retried=<n> loaded: A B* ...` (`*` owns the radio job) |
| `app putb NAME` | hex lines, each answered `AK <bytes>`, then a single `.`: becomes `/apps/NAME.elf`. Up to 512 KB |
| `app stop` | ends the app's radio job, as it ends a `.nap` row |
| `shot rec N` / `shot dump` | keep the next N frames that reach the panel (PSRAM, up to 600), then send them as `FR <i> <ms> <row> <hex>`: real frames at their real times, for pictures of a screen that moves |

Errors are `ER app open NAME: ...`. A name the node does not export shows as `ER app: NAME is not in the node SDK`, and the app is not opened.

## The loader

- Espressif's `elf_loader` copies the app into PSRAM: text, rodata, data and bss. It runs the text through the S3's instruction bus alias of the same memory (`CONFIG_ELF_LOADER_LOAD_PSRAM`, `CACHE_OFFSET`), then applies `R_XTENSA_RELATIVE`, `JMP_SLOT` and `GLOB_DAT`.
- Names resolve against `node_napp_syms.c` first, then the loader's libc table.
- Apps stay loaded (fw 0.10.0). At boot, after the app list, every `.elf` is read into PSRAM once (`AN apps cached 4 (74808 bytes) in 119 ms`). An app is relocated the first time it opens and stays: opening another one only switches the screen. Switching reads nothing from the card, so it works while a radio job runs (the card shares the radio's SPI bus). First opens measured: BUG HUNT 6.3 ms, RF WATCH 3.3 ms, CLOCK 1.5 ms, GPS 1.3 ms.
- Every loaded app's `tick` runs each UI pass; BLE adverts and GPS lines go to every loaded app that asked. Prefs are kept per app file.
- One radio job at a time: an app's `napp_radio_start` stops another app's job first. RF WATCH kept its 5.9 s cycle (900 MHz rows 93 ms, 2.4 GHz 112 ms) while BUG HUNT was on screen.
- Cost in the firmware: 0.9.0 is 0x15a6d0 bytes against 0.8.0's 0x152a40, about 31 KB more, even with RF WATCH taken out. The loader, the export table, and the libm and libgcc routines it pulls in cost more than RF WATCH did. From the next app moved out, each one is a saving. RF WATCH as an app is a 17 KB file on the card.
- BUG HUNT out (fw 0.10.0): 0x15a830 bytes at 0c67c6eb0, 0x152960 without it, 32,464 bytes smaller. Its sweep runs at the same pass time from PSRAM (BUGHUNT.md).
- `NAME ARGS...` on the console, for a NAME that is not a node command and has `/apps/NAME.elf` on the card, opens that app when it is not open and runs its `cmd` with ARGS (`bughunt room 2`).

## What stays in the firmware (fw 0.10.0), and why

| | Flash | Why it stays |
|---|---|---|
| node_ui_apps.c: SUB-GHZ, LORA MESH, 2.4 GHZ, WARDRIVE, REMOTE, P4 LINK, settings | 43.7 KB | the screens of the radio jobs the P4 also drives (watch, survey, census, mesh, wardrive): they read the jobs' tables, which would become SDK names an app depends on; and the node's own jobs would need a card to show anything |
| node_ui_dr.c: DRONES list, radar, NEW DRONE toast | 6.4 KB + 10.7 KB PSRAM | the toast is a safety alert on any screen; it would stop with no card or before the app is first opened |
| node_ui.c, node_ui_draw.c: menus, settings, the drawing calls apps use | 24.5 KB | the host |
| census_dsp, node_mesh, node_radio | 33.5 KB | real-time radio paths |

- Whole-image ceiling of the rest: libmain is about 168 KB of the 1.39 MB image; IDF, BLE and Wi-Fi are the rest. Moving every remaining screen out would save under 51 KB (3.7 %), and the factory partition already has 0x23270 bytes (141 KB) free.
- Speed from PSRAM: BUG HUNT's pass 246..252 ms as an app against 464 passes in 120 s built in; RF WATCH's 5.9 s cycle unchanged; SWEEP 118 ms for 128 looks.

## Pins by role (fw 0.12.0)

Parts you add to the P5 header get a role, not a GPIO number in the app. Whoever wires the part picks the pin on SETTINGS > PINS, with `pins set ROLE PIN`, or in `/node/pins.txt` on the card. The app asks for the role.

| Role | Kind | Default | What for |
|---|---|---|---|
| `keys_btns` | ADC1 in | IO2 (P5-15) | the TK21 button ladder (node) |
| `keys_press` | in | IO47 (P5-6) | the TK21 stick press (node) |
| `stick_sda`, `stick_scl` | I2C | IO8, IO9 (the OLED bus) | the ADS1115 under the stick (node) |
| `i2c_sda`, `i2c_scl` | I2C | IO8, IO9 | sensors on I2C (`napp_i2c`) |
| `uart_rx`, `uart_tx` | UART | off | a second GPS, a sensor (`napp_uart_*`, UART2) |
| `buzzer`, `servo` | PWM | off | `napp_pwm` |
| `led` | out | off | `napp_gpio_*` or `napp_pwm` |
| `button` | in | off | `napp_gpio_*` |
| `aux1`, `aux2` | in or out | off | anything else |

- The defaults are the wiring of fw 0.11.0, so a node without a file behaves as before.
- **Rules**, in `main/pins_core.c` (tested by `test/run_pins_test.py`, 392 checks):
  - Only P5 pins: IO47, 48, 39, 42, 44, 43 and 2.
  - Never a board pin: LR2021, SD, OLED, GPS, PPS IO7, LED IO18, fan IO41, USB, flash, PSRAM.
  - Never a strap: IO45 is on P5, IO46 is on P6.
  - An ADC role needs ADC1, and IO2 is the only free one.
  - Two roles never share a pin, except one I2C line of one bus. Two SDA roles may share a pin if their SCL roles share one too.
  - IO8 and IO9 are the OLED bus: SDA roles on IO8 and SCL roles on IO9 only.
  - Each I2C pair is both set or both off.
  - Only one I2C bus may sit off IO8 / IO9, because the S3 has two I2C ports.
- `/node/pins.txt` is one `role pin` per line. A pin is written `47`, `IO47`, `P5-6` or `off`, and `#` starts a comment.
  - At boot the NVS copy is used. Once the card mounts, the file wins if it parses and passes the rules. A missing file is written from the map.
  - A role the firmware does not know is skipped and counted. A bad line refuses the whole file, and the NVS copy stays.
- GPIO, ADC, PWM and UART roles apply at once: the TK21 driver follows a change on its next poll. I2C roles apply at the next boot.
- **Calls**, all in `napp_core.h`:
  - `napp_pin("role")` returns the GPIO, or -1. The first -1 says so on the console once.
  - `napp_gpio_mode/set/get`. They refuse the node's `keys_*`, the I2C and the UART roles.
  - `napp_pwm(role, hz, duty_permille)`: 20 Hz to 40 kHz, two at once. A servo is 50 Hz at duty 50..100.
  - `napp_i2c(addr, w, wn, r, rn)` and `napp_i2c_probe` on the `i2c_*` bus.
  - `napp_uart_open/read/write/close`: one app at a time.
  - What an app sets up is let go when it is unloaded.
- **The manifest:** `napp.json` in the app folder, `{"pins": ["led", "button"]}`.
  - `napp.py build` checks the names against the firmware's roles.
  - It stores them in the `.elf` as a `.napp_pins` section. The section is not loaded: the loader reads it from the file.
  - `napp.py check` prints them.
  - On opening, the node says `AN app NAME: needs pin role led, not mapped (SETTINGS > PINS, or pins set led PIN)` and logs `NAME: N PINS UNSET`.
- The I2C bus is heard below 1 GHz (RF HOLD, UI.md). An app that talks I2C during a sub-GHz job puts spurs in it, so check `napp_job()` first.

## SDK rules

- API 1 is `NAPP_API` in `napp_core.h`. An app built for another API is refused at `napp_register`.
- Adding a name to `node_napp_syms.c` keeps API 1. Removing or changing one breaks apps, so that takes a new API number.
- fw 0.10.0 adds (API 1 still): `napp_next_frame(ms)` (an app that animates asks for its next frame; the OLED otherwise draws every 250 ms, or 66 ms while something moves), `napp_fb()` (the frame buffer: page layout, `fb[(y >> 3) * 128 + x]`, bit `y & 7`), `napp_gps_info`, `napp_utc` (the GPS's RMC second, counted on from the PPS edge when the PPS runs), `napp_nmea` (every GPS line), `napp_lr_open/cmd/get/reg/fifo/hz/rxpath` (the LR2021's own modems, raw, inside `radio()` only, as the MESH job drives them), `cfg_draw`, `text_dark`, `strcpy`, `strcat`, `__bswapsi2`, `__bswapdi2`. An app that uses them needs fw 0.10.0: on 0.9.0 it is refused with the missing name.
- fw 0.11.0 adds (API 1 still): `napp_lines(fn)` (every line the node emits, the console and P4 protocol, to the app), `napp_node_cmd(line)` (a node command as if typed; queued; the screen stays on the app; host-only commands such as `mesh arm` and `mtx` refuse it), `napp_job()` (the job now, the MESH preset, and whether the wardrive runs). With them an app is the screen of a node job: WARDRIVE, MESH RX and ZIGBEE start the node's own `wd` and `mesh` jobs and read their lines, so the radio rules (one job at a time, RF hold, receive-only unless armed from the P4 or USB) stay the node's.
- fw 0.12.0 adds (API 1 still): `napp_pin`, `napp_gpio_mode`, `napp_gpio_set`, `napp_gpio_get`, `napp_pwm`, `napp_i2c`, `napp_i2c_probe`, `napp_uart_open`, `napp_uart_read`, `napp_uart_write`, `napp_uart_close` (Pins by role, above). A `cfg_draw` hint that starts with `!` shows over OK: APPLY.
- `cfg_draw` gives an app the node's settings page look (rows with a value that LEFT / RIGHT change, the hint at the bottom); `list_draw` the list look. Use them, so every app looks and moves the same.
- The SDK gives apps the node's own drawing calls and its radio helpers, not raw SPI. One radio job at a time, and the OLED's RF hold, stay the node's rules.
