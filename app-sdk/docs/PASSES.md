# Satellite passes from the pitch alone

`lib/lap_pass.h` needs three things: the frequency a satellite sends on, how high
it flies, and readings of the frequency you heard, each with its time. No orbit
data, no position, no clock.

    lap_pass_obs_t o[96];                       // seconds, and heard minus sent in Hz
    lap_pass_t p;
    if (lap_pass_fit(o, n, 1626270833.0, LAP_PASS_IRIDIUM_KM, 15000, &p) && p.sure)
        say("nearest in %.0f s, %.0f km", p.t0 - now, p.near_km);

## Why it works

A satellite on a circle of radius r goes round in a time that follows from its
height alone (6020 s at 780 km). The distance to you is

    d(t)^2 = R^2 + r^2 - 2 R r cos(side) cos(w (t - t0))

with R the earth's radius, w the turning rate, t0 the moment it is nearest and
`side` the angle between you and the track over the ground. The pitch is off by
-f/c times the change of d. Near passes fall fast and through a steep middle,
far ones slowly, so the shape of the fall gives `side`, and with it the distance.
The middle of the fall gives t0. A receiver that is off by itself moves the whole
curve up or down and is found as a third unknown. The height over the horizon
follows from the distance:

    sin(up) = (r^2 - R^2 - d^2) / (2 R d)

`lap_pass_fit` tries t0 and `side` on a coarse net, then closes in, and leaves
out readings that lie far off.

## What it cannot tell

- Which side it passed on. The curve is the same left and right of you, so there
  is no direction to point at.
- Anything when the height is wrong. It is assumed, not measured. Give the right
  one: a satellite 5 % higher comes out about 5 % further.
- The turning of the earth and the flattening of the orbit are left out.

## The +- behind the figures

The fit walks away from the best answer, the other unknown following along, until
the misfit has grown by more than chance: that is the range the readings allow.
The sums themselves are no better than 2.5 % of the distance once the satellite
has gone by, and 5 % while it is still coming, so the error never says less.
Example: 982 +-49 miles is the 5 % of a satellite still coming, 537 +-13 the 2.5 %
of one that went by. The readings alone were
better than that.

`tests/test_pass.c` checks this against a tilted orbit over a turning earth, which
the library knows nothing of, and `bench/tests/test_iridium_app.c` does it from
raw samples: four passes between 11 and 84 degrees, all true values inside the
error that was written.

A radio's own error stays the same for hours. Once a whole pass gave
`p.offset_hz`, take it off the next readings and allow 1000 Hz instead of 15000:
the next answer comes sooner.
