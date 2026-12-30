# Counting aircraft over a fixed interval

Include `lap_air_window.h` from the SDK library. Keep the window in app state.
Start it with a monotonic timestamp and duration in microseconds. The first
instant counts and the end instant belongs to the next window.

    lap_air_window_start(&window, now_us, 60000000);
    // Once per accepted frame
    lap_air_window_add(&window, heard_us, icao);

Call the helper after CRC and address validation. Pass zero for an accepted
frame without an ICAO address. It contributes to `good` only. Repeated
addresses count once in `distinct`. When `overflow` is true, more than 128
different addresses arrived. Discard that interval for comparisons that
need exact counts. Start again for each interval and keep the same clock
and receiver throughout. The helper does no I/O.

On a board with the LR2021 as the sole ADS-B source, use
`adsb window start` and read `adsb window` after 60 seconds. Check the
source, elapsed time and overflow flag before using the counts. The command
reports aggregate counts without printing any aircraft addresses.

The experimental LR comparison exposes the path in `lora lrair`. A report of
`copied=0` uses the verified packet ring. With `copied=1`, the adapter sends
the first four bytes of the normal FIFO read to the chip. Each candidate
still needs a matching echo and mask. Mismatched or missing replies leave
the frame in the decoder queue. Check `session`, `checked`, `mismatch` and
`faults` before comparing a window. Record the path with the CPU figures.
