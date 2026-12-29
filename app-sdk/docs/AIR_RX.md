# Experimental traffic receivers

Compile `lib/lap_air_rx.c` with your app. Start with a zeroed `lap_air_rx_t`.
The packet profiles use the radio RX grant. Select a radio with the matching
mode through `lap_radio_modes`. Each session occupies one receiver on one
channel. Switching channels leaves gaps. Nothing here transmits.

```c
static lap_air_rx_t rx;
static lap_air_report_t report;

int listen(int radio)
{
    return lap_air_listen(&rx, LAP_FANET_868, radio, NULL, 0);
}

int poll_traffic(void)
{
    return lap_air_next(&rx, &report);
}

void stop_traffic(void)
{
    lap_air_close(&rx);
}
```

Open returns zero on success. Poll returns one for a new report, zero for
no usable report and a negative code on error. Check asynchronous radio setup
with `lap_packet_status(rx.handle, &status)`. Stop before changing inputs or
leaving the app. `lap_air_parse` accepts complete packets in memory and never
opens hardware. Keep test data separate from live observations.

* `LAP_FANET_868` and `LAP_FANET_920` use 868.2 and 920.8 MHz respectively.
  They receive ordinary broadcast tracking frames (type 1, no extended header).
  The radio must check the LoRa CRC. Supply only verified payloads to the
  memory parser. Aircraft types include paraglider (1) and glider (4).
  See the [FANET protocol](https://github.com/3s1d/fanet-stm32/blob/master/Src/fanet/radio/protocol.txt).
* `LAP_ADSL_8682` and `LAP_ADSL_8684` cover the two M-band frequencies.
  Input is 50 Manchester-coded bytes after sync. The reader accepts only
  [ADS-L Issue 2](https://www.easa.europa.eu/sites/default/files/dfu/2025-09-24_ads-l_4_srd860_issue_2_final.pdf)
  traffic reports with scrambling disabled (key index 3), CRC-24 and no
  signature. It rejects scrambled messages, FEC and other versions.
* `lap_air_listen(&rx, LAP_PFLAA, 0, port, 38400)` reads a mapped UART at
  the selected baud rate. Use a receiver with documented PFLAA output and
  a suitable electrical interface. Connect the data input only. The reader
  checks the NMEA checksum and requires a six-digit hex address, type and
  all three relative offsets. It skips no-track reports. North, east and
  vertical metres are relative to the external receiver. The data port can
  report traffic from several systems. See [FTD-012 section 8.2](https://www.flarm.com/wp-content/uploads/2024/04/FTD-012-Data-Port-Interface-Control-Document-ICD-7.19.pdf).
  No proprietary radio protocol is implemented.

These profiles have synthetic tests only. No interoperability, coverage or
collision warning claim is made. Check local radio requirements before use.
