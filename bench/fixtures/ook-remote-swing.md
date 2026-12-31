# ook-remote-swing-short.iq, ook-remote-swing-long.iq

Two over-air captures of a test transmission (HackRF, 433.920 MHz, on/off
keying, made for this test): 24 bits A5C3E1 as 1:3 and 3:1 pulses of 350 us,
sync 1:31, repeated. Stored by DISSECT on a T-Display P4 with an SX1262,
2026-12-30: signed 8-bit I, Q at 125,000 S/s, no header, centre 433.920 MHz,
trigger floor -29.1 dBFS.

The carrier is within 200 Hz of the tuned frequency, where the one-bit
receiver swings between two strengths inside a pulse. Before the averaged,
quarter-height slicing both were unreadable. Used by `tests/test_lap_sig.c`.
