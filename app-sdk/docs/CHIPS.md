# The keyboard's radio chips, register by register (API 2.17)

`lap_mixrf_*` (API 2.15) runs the T-MixRF keyboard's CC1101, nRF24L01+ and
ST25R3916 for you. These two calls reach their registers while it does.
The manifest needs `.flags = LAP_CAP_RADIO_RX`.

| Call | Does |
|---|---|
| `lap_mixrf_spi(radio, tx, n)` | queues one transaction, up to `LAP_MIXRF_SPI_MAX` bytes; a ticket above 0 |
| `lap_mixrf_spi_result(ticket, rx, cap)` | what the chip sent back, its status byte first; `LAP_RX_EAGAIN` until then |

```c
/* The CC1101's own idea of how far off the signal is. */
static int ticket;
static void draw(void)
{
    static const uint8_t ASK[2] = { 0xC0 | 0x32, 0 };          /* FREQEST, a status register */
    uint8_t rx[2];
    if (!ticket) { ticket = lap_mixrf_spi(LAP_MIXRF_SUBGHZ, ASK, 2); return; }
    const int n = lap_mixrf_spi_result(ticket, rx, 2);
    if (n == LAP_RX_EAGAIN) return;
    ticket = 0;
    if (n == 2) lap_printf(0, 0, LAP_ATTR(LAP_CYAN, LAP_BLACK), "%+.1f kHz", (int8_t)rx[1] * 1.587);
}
```

The app must be running that radio: start it with `lap_mixrf_listen`,
`lap_mixrf_packets`, `lap_mixrf_nfc` and so on. The board's own reads go on
between yours, and a mode started again sets its chip up afresh.

## The bytes

| Chip | Read | Write |
|---|---|---|
| CC1101 | `0x80 \| reg`, `0xC0 \| reg` for a run and for the status registers 0x30 to 0x3D | `reg, value` or `0x40 \| reg, values` |
| nRF24L01+ | `reg` | `0x20 \| reg, values` |
| ST25R3916 | `0x40 \| reg` | `reg, values` |

## What is refused

`LAP_RX_EACCES`, before anything reaches the chip: strobes and registers that
start a transmission or set its power, the transmit FIFOs, the nRF24's
automatic answers, the reader's field, resets and sleep, the ST25R3916's
interrupt registers, and anything the chips' datasheets do not list. The rule
is a list of what may pass (`components/lakeshark/board/ls_mixrf_raw.h`), and
`bench/tests/test_lap_217.c` checks it for every header and value.

## On the PC

`lssim` models the three register files: writes stick, RSSI and FREQEST move.
Nothing is received.
