# The user pin map

Add-on parts (a second I2C sensor, an extra GPS, a radio module, buttons, LEDs,
a buzzer, a servo, a potentiometer) go on the board's free header pins. The
user assigns each part's signal once in the **PINS** app, and
every app asks by **role**. An app never hard-codes a GPIO, so the same `.lap`
runs on a T-Display-P4, a P4-NANO or a Tab5 whatever the wiring.

## Roles

| Role | Kind | For |
|------|------|-----|
| `i2c2.sda` `i2c2.scl` | I2C | a second I2C bus. The board's own I2C pins may be given: the bus is then shared with the board's parts |
| `uart.rx` `uart.tx` | UART | an extra GPS or a sensor. `uart.rx` is the board's receive line (the part's TX lands on it) |
| `spi.cs` `spi.irq` `spi.busy` `spi.rst` | GPIO | an extra radio on the board's radio SPI bus. **Settings > LoRa port: header** uses these when no header pins were set by hand |
| `btn1` .. `btn4` | input | buttons to ground |
| `led1` `led2` | output | LEDs, relays, enables |
| `buzzer` `pwm1` `pwm2` | PWM | tones, dimming, servos |
| `adc1` `adc2` | analog | GPIO 16-23 and 49-54 only |

## The file

PINS saves `/sdcard/lakeshark/pins.txt`; it can be written by hand too. One
`role gpio` per line, `#` starts a comment, `none` (or `-`) unmaps, `GPIO26`
and `IO26` read as `26`:

```
# LakeShark pin map
led1 26
btn1 27        # to GND
i2c2.sda 32
i2c2.scl 33
adc1 53
```

The board reads it at boot. A line it cannot use is left out and said: in the
PINS app's message line and on the console (`pins: ... left out`). A role
given twice keeps its last line; two roles asking for one pin, the earlier line
keeps it. With no file nothing is mapped and the board behaves as it always did.

## What is refused, and why

Each board blocks the pins it uses itself and says why in PINS: the radio, the
SD card, the display, the keyboard, audio, the C6/C5 link, Ethernet, the
console UART, the boot straps (34-38; GPIO36 is a strap: a part on it can stop
the board flashing). On the P4-NANO GPIO45 switches the SD card's power and is
refused; pins the NANO's add-on wiring table (PINS > WIRING) uses are refused
while it does. GPIO 39-48 are powered from LDO channel 4: the board holds it at
3.3 V for a pin given one, or refuses with the reason if it cannot. On the
T-Display-P4 the user pins are the 2x8 header's even row (25, 26, 27, 32, 33,
53, 54) and the keyboard sockets; 36 and the keyboard's own 45-48 show as blocked.

Two roles never share a pin, except `i2c2.sda` / `i2c2.scl` on the board's own
I2C pins (one bus, shared).

## PINS on the board

The roles sit under seven part keys (I2C, UART, SPI, BTN, OUT, PWM, ADC);
tap one, or TAB, to show its roles as cards. The selected card has `-` and
`+` keys either side of its pin to step through the pins it may have; `0-9`
type a GPIO, `N` unmaps. Below, the header is drawn as it sits on the board,
one housing per connector: each pin wears the chip of the role on it in that
role's colour, a pin the board keeps wears a red chip with the reason (boot
strap, keyboard, radio), and tapping a pin gives it to the selected role.
**SAVE** checks the whole map and writes the file; apps see it at once.
**TEST** works the selected role's pin for real: an output is driven (SPACE
toggles it), an input is traced as it reads, an ADC shows millivolts, an I2C
pair is scanned. OPTIONS holds UNDO, RELOAD CARD, CLEAR ALL and the test's
input pull. On the NANO, `W` switches to the board's own add-on wiring.

## The calls

```c
int lap_pin_get(const char *role);                 /* GPIO, or -1 */
int lap_pin_mode(const char *role, int mode);      /* LAP_PIN_INPUT/PULLUP/PULLDOWN/OUTPUT/OPEN_DRAIN */
int lap_pin_write(const char *role, int level);
int lap_pin_read(const char *role);                /* 0/1; pull-up on first use */
int lap_pin_pwm(const char *role, uint32_t hz, uint16_t duty);   /* duty of 65535; hz 0 stops */
int lap_pin_adc(const char *role);                 /* millivolts, about +-5 % */
int lap_pin_i2c_open(const char *bus, uint32_t hz);              /* "i2c2" */
int lap_pin_i2c_xfer(int h, uint8_t addr, const void *tx, size_t tx_len, void *rx, size_t rx_len);
int lap_pin_i2c_close(int h);
int lap_pin_uart_open(const char *port, uint32_t baud);          /* "uart" */
int lap_pin_uart_write(int h, const void *data, size_t len);
int lap_pin_uart_read(int h, void *buf, size_t cap);             /* never waits */
int lap_pin_uart_close(int h);
/* in the header: lap_pin_mapped, lap_pin_servo(role, us), lap_pin_tone(role, hz), lap_pin_pressed(role) */
```

Errors are negative: `LAP_PIN_ENOMAP` (role not mapped), `LAP_PIN_EINVAL`,
`LAP_PIN_EBUSY` (another app holds the pins, or no UART or PWM timer is free),
`LAP_PIN_EIO`, `LAP_PIN_ENOTSUP`. One app at a time holds pin hardware; it is all
put back when that app closes.

- The T-Display-P4 universal image has no room for the ADC driver: there
  `lap_pin_adc` answers `LAP_PIN_ENOTSUP` (the adc roles can still be mapped).
  Builds with the driver (P4-NANO, Tab5, Waveshare) read it.
- On the board's own I2C bus a read needs a register write first (`tx_len` > 0);
  an empty transfer is an address probe. On other pins any shape works.
- I2C on pins other than the board's bus is clocked by the CPU, about 100 kHz.
- PWM roles share two timers: two different frequencies at once at most.
- The UART uses a free port (not the console); 1 KB is buffered.

## app.json

List the roles the app needs and `lap.py build` compiles them in (`LAP_PINS`):

```json
{ "pins": ["led1", "btn1", "adc1", "i2c2.sda", "i2c2.scl"] }
```

When the app opens, the board names the roles that are not mapped in a notice
that opens PINS when tapped. The app still opens: `lap_pin_get` answers -1 for
those, so say so on screen. `lap.py info` shows the list.

## In the simulator

lssim reads `sdcard/lakeshark/pins.txt` beside it. Levels written read back,
the ADC reads 1650 mV; I2C and UART answer `LAP_PIN_ENOTSUP`.

The example is [apps/pin_kit](../apps/pin_kit/main.c).
