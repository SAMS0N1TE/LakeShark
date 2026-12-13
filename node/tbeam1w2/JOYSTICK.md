# TK21 joystick on the T-Beam 1W2 node: plan

The Lonely Binary TK21 (slim joystick) as the node's own controls, so the OLED UI works without the P4.

## What the TK21 gives

Its 6-pin header: `KEY Y X BTNS 3V3 GND`.

- `X`, `Y`: the stick, two pots, analog. A typical stick rests near 1600 counts (12-bit) and moves about 1175..1385 counts each way.
- `KEY`: the stick press. It is active high and has its own 10k pull-down, so the GPIO needs no pull.
- `BTNS`: six buttons on one resistor ladder. A reading gives one button at a time. The thresholds are in `app-sdk/native/tk21/tk21.c` (2475, 1375, 963, 743, 605, 275 mV).
- The game firmware names the six: U5 = A, U6 = B, U7 = X, U8 = Y, U11 = MENU, U10 = ALT (`game-firmware/main/settings.h`). On the board they are face buttons; the case's d-pad cross sits over U5..U8.

## Free pins on the T-Beam 1W2

- Header P5 has IO47, IO48, IO39, IO42 and IO2. P6 has IO46, a strapping pin, so leave it off.
- Of these, only IO2 is an ADC1 input (ADC1_CH1). ADC2 (GPIO11..20) loses to Wi-Fi while wardrive runs, and none of its pins are free anyway.
- These are already taken: IO4 for the battery (ADC1_CH3), IO14 for the PA thermistor (ADC2_CH3), IO7 for GPS PPS, IO18 for the LED, and IO8/IO9 for the OLED I2C.
- So there is one analog line for three analog signals.

![TK21 + ADS1115 wiring to P5](JOYSTICK_wiring.png)

(`python ui_host/draw_wiring.py JOYSTICK_wiring.png` redraws it.)

Since fw 0.12.0 the pins below are the defaults of the pin map (SETTINGS > PINS, `pins`, SDK.md): `keys_btns`
IO2, `keys_press` IO47, `stick_sda` / `stick_scl` IO8 / IO9. The press and the ladder can move (the ladder only to an
ADC1 pin, and IO2 is the only free one), the stick's ADS1115 to its own bus off the OLED's.

## Phase 1: buttons and press (no extra parts)

| TK21 | T-Beam P5 pin | |
|---|---|---|
| BTNS | 15 (IO2) | ADC1_CH1, 12 dB attenuation |
| KEY | 6 (IO47) | input, internal pull-down (the TK21 also has 10k) |
| 3V3 | 11 | never 1 (VBUS) or 2 (VBAT): over 3.3 V on IO2 kills the pin |
| GND | 12 (or 3) | |
| X, Y | not wired | Phase 2 |

P5 from the schematic (T-Beam_1W_V1.1.pdf): 1 VBUS, 2 VBAT, 3 GND, 4 IO9 SCL, 5 IO8 SDA, 6 IO47, 7 IO48,
8 IO45 (strap, leave off), 9 IO39, 10 IO42, 11 3V3, 12 GND, 13 IO44 RXD, 14 IO43 TXD, 15 IO2.

Built (node_keys.c): the keys stay off until a TK21 is seen on IO2. A pull-up test every 2 s: a floating pin
reads full scale, the ladder pulls it down. `keys [secs]` prints the ladder mV, KEY and the held keys ten
times a second.

- This gives seven keys with no I2C. The radio never hears them, so they keep working through RF HOLD.
- Firmware: add `main/node_keys.c`. It reads the ladder through the node's own ADC1 handle, because `node_main.c` already owns ADC1 and the `tk21` component opens its own unit. Reuse the decode from `tk21.c`: an 8-sample average, conversion to mV through calibration, the six thresholds, and a key counts once it is stable for 2 polls.
- Poll from the OLED task's 20 ms wait loop, next to the USER and BOOT keys.
- The board keys: USER is the next row (held 600 ms: OK), BOOT is BACK, so the menus work with no TK21.

Key map (UI keys from `node_ui.h`). The case puts a rocking d-pad cross over A/B/X/Y, so they work by position
(portrait, screen up): X up, B down, A left, Y right. Built in node_keys.c.

What each key does is in UI.md (fw 0.4.0): the stick and its press are fixed, X/B/A/Y, ALT, MENU and the holds
are mapped on SETTINGS > BUTTONS, and nothing needs the uncapped MENU key.

The stick sits a quarter turn round in the case, so its X axis is up / down and Y is left / right (`axis()` in
node_keys.c). It is read on held sub-GHz jobs too: a 20 s census at 433.92 heard no bursts from its I2C reads.

The stick press, MENU and ALT give a tap on release and a long press at 600 ms (`KE_OK_LONG` for the press).

Test without the TK21: `keys tap up|down|left|right|ok|ok_long|menu|menu_long|alt|alt_long|stick_left|..`
presses one key, and `shot` reads the screen back.

## Phase 2: the stick (Lonely Binary ADS1115, built)

In the case the ADS1115 sits in the chin, soldered to P5, header off and wires flat. A
Qwiic plug in CN2 would stick out through the case wall, so the Qwiic ports stay for tests with the case open
(CN2 = GND, 3V3, SDA IO8, SCL IO9; CN1 is the UART). The TK21's 3V3 / GND hop from the ADS1115's VCC / GND.

| ADS1115 | goes to |
|---|---|
| VCC, GND | P5-11 (3V3), P5-3 (GND; or P5-12) |
| SCL | P5-4 (IO9) |
| SDA | P5-5 (IO8) |
| A0 | TK21 X |
| A1 | TK21 Y |
| ADDR, ALERT, A2, A3 | leave as shipped: ADDR pad open = 0x48 (shorted = 0x49; the firmware finds either) |

- Built in node_keys.c: probed every 5 s (not in RF HOLD), one conversion between polls, A0 and A1 in turn. The
  rest is taken once the stick sits still near the middle (4 readings within 40 mV), then follows slow drift.
  Reads are at least 8 ms apart: back to back, the second read got the other channel's old result.
- Past half throw is one step; held, it repeats after 450 ms and then every 220 ms. Back under a quarter re-arms.
  Left / right change tabs, up / down pick and move in menus. If a direction comes out wrong, change it in axis().

## Bring-up checks

- Console `keys`: raw ladder mV, the decoded key and the KEY level, ten times a second for 5 s (like `tk21_log`). Use it to confirm the thresholds on this board's 3V3.
- `census 434.00 thr=5` for 60 s with the keys wired and idle: the count at 0k should not rise over the plain hold figure (0 to 2 in 40 s).
- Same with the ADS1115 fitted (Phase 2) and the OLED held.
