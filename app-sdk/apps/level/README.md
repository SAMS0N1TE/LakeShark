# CARRIER LEVEL

One frequency, how strong it is, and which way it comes from. FOX HUNT leads you to a sender;
this app measures the antenna in your hand and the spot you stand on.

- LIVE: the level in big figures, the last second, the last minute.
- TURN: turn round slowly with the board held flat. The green line is this turn, the grey one the
  turn you kept with KEEP. The yellow line points at the strongest way. WIDTH is the angle between
  the two ways 3 dB below it, OVER BACK is how much stronger the front is than the opposite way.
- STATS: every minute of the last 90 with its lowest, mean and highest level.

A direction is only named after half a turn, when the ways differ by 4 dB or more and the level
changes slowly along the turn. A signal that flutters gives NO CLEAR WAY.

Directions are from north when the compass is set up. Without it they are counted by the gyro from
where the turn began, and the page says so. A long turn on the gyro alone drifts.

Levels are dBFS, the receiver's own scale. They compare two antennas or two places on one radio at
one gain setting; they are no field strength. Set a fixed gain in OPTIONS before you compare.

The round picture and its figures are in `lib/lap_polar.h` for your own apps.
