# How far another board is (API 2.21)

Two boards with the LR2021 radio measure the distance between them. One sends
a question, the other one's chip answers by itself a fixed time later, and the
first chip times the round trip to a few billionths of a second. It needs no
GPS and works indoors.
[CALLS.md](CALLS.md#how-far-another-board-is-api-221) has the short programs.

| Call | What it does |
|---|---|
| `lap_range_start(&cfg)` | takes the LoRa radio: `LAP_RX_OPENING`, `LAP_RX_EBUSY` while another app measures, `LAP_RX_EUNSUPPORTED` without the chip |
| `lap_range_read(out, max)` | the measurements since the last call, oldest first, 32 are kept |
| `lap_range_status(&st)` | questions sent, answered, and how many of the other board's were answered here |
| `lap_range_stop()` | gives the radio back; closing the app does the same |

Run the same `pair`, `hz` and `far` on both boards. A board answers whenever it
is not asking, so both can show the distance at once. With `ask_ms` 0 it only
answers.

- `m` counts from a zero that belongs to the two boards: -5.6 m for one pair,
  -6.9 m for another. Put them side by side, take the middle of 40 or more, save
  it and subtract it. `far` has a zero of its own, 1.9 m away from the other.
- One measurement scatters by about 0.8 m. Some come 4 to 5 m too long: one in
  forty with one pair, one in five with the other, and fewer above 920 MHz. The
  middle one of nine leaves them out and stays within about 0.5 m.
- Say how sure a figure is from the answers in hand. A good
  measure is how far eight in ten of the last forty lie from their middle.
- Two fixed boards on different frequencies differ by up to 4 m, because of
  reflections. Zero and measure on the same `hz`.
- A wall or a detour over a reflection makes the way longer, never shorter.
- `far` hears signals ten times weaker and takes 45 ms a question, not 6.
- The figures are from two boards that did not move. No one has walked a tape
  measure with it yet.
- MESH pauses while an app measures. The other board needs an app or a node
  firmware that answers: MESH on its own does not.
