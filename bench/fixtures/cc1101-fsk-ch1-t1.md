# cc1101-fsk-ch1-t1-strong.iq, cc1101-fsk-ch1-t1-weak.iq

Two over-air captures of the same CC1101 beacon (433.198 MHz, 2-FSK, 2,400
baud, sync D391 D391, payload 01 01 00 01, CRC 9435) as DISSECT stored them on
a T-Display P4 with an SX1262, 2026-12-30: signed 8-bit I, Q at 125,000 S/s,
no header, centre 433.200 MHz, trigger floor -30.4 dBFS.

Before the edge clock they read as 2,098 and 2,531 baud. Used by
`tests/test_lap_sig.c`.
