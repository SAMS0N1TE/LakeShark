# SGP4 satellite passes

PASSES is a store app for planning passes over an observing site. It uses the
SDK's existing storage, GPS, HTTPS and receive-only radio calls. The app and
the orbit library compile together. They require no new firmware exports.

## Plan a pass

1. Put a plain-text TLE file in a public card folder such as `documents`.
   Open **FILE** and grant read access to that file. The file can contain
   multiple line pairs, with optional object names.
2. Let GPS acquire a fix or tap **POSITION** and enter latitude, longitude
   and optional height in feet, separated by spaces. Use signed decimal
   degrees. Height defaults to sea level. Predictions and element age need
   a synchronized UTC clock.
3. Use **PREV** and **NEXT** to choose one of the next six visible passes
   in the 48-hour search. A pass already in view shows its remaining track.
   The plot is north-up with the horizon at the outer ring and zenith at
   the center. Green is the rising end, yellow the setting end and white
   the peak. The countdown uses the board clock and switches to minutes
   remaining at rise. The schedule uses the board's current local offset
   when available and labels UTC otherwise. A pass across a daylight-saving
   change uses the current offset until the board clock changes.
   A deep-space object that stays above the horizon for the entire search,
   such as GOES from a site within view, shows its current azimuth,
   elevation and range with a green point on the sky plot.
4. Tap **OPTIONS** to open the tray for **OBJECT**, **GPS** and **WI-FI**. For a
   Wi-Fi import, join a network in LINK, then enter an HTTPS URL that returns
   plain TLE text. Accepting the URL requests it once. Redirects are refused.
   The app holds the catalog, position and URL in memory for the open session.

**FREQ** accepts MHz for the selected object. TLEs carry orbit elements
and have no frequency field. **TUNE** opens a spectrum-only receiver session
at the entered frequency. **RX STOP** releases it, as does leaving the app.
Tuning uses the entered frequency directly. Keyboard shortcuts are F for
file, P for position, K for RX frequency, T for tune or stop, W for Wi-Fi,
G for GPS, O for options, B for objects and arrow keys for passes.

The reported age is time since the element epoch. PASSES warns after seven
days and pauses predictions after 30 days or when the epoch is more than
24 hours in the future. A failed import preserves the current catalog.
Each source is limited to 8 KiB and 24 different objects. The app reports
malformed, unsupported and over-cap entries when a mixed import succeeds.
The host asks for the app's network capability on launch, including when
the user plans to use a file. The app submits a request only after the user
accepts the HTTPS URL.

## Use the SDK library

Include `lap_sgp4.h` and compile `lib/lap_sgp4.c`. Standard SDK app builds
pick up the library automatically. Standalone host callers can compile it
with C11 and link the math library. The source and header are MIT-licensed
under `lib/lap_sgp4.LICENSE`.

```c
lap_sgp4_t orbit;
lap_sgp4_site_t site = { .lat_deg = latitude, .lon_deg = longitude, .altitude_m = height };
lap_sgp4_look_t look;
if (lap_sgp4_init(&orbit, line1, line2) == LAP_SGP4_OK &&
    lap_sgp4_look(&orbit, &site, utc_seconds, &look) == LAP_SGP4_OK) {
    /* look.az_deg is clockwise from north, look.el_deg is above horizon. */
}
```

`lap_sgp4_teme` returns position in km and velocity in km/s in the TEME
frame. `lap_sgp4_look` reports topocentric azimuth, elevation, range and range
rate, positive when receding. For a schedule, initialize `lap_sgp4_scan_t`
with a UTC interval and an elevation mask. Call `lap_sgp4_scan_step` with
a sample budget and consume each returned pass. The scan owns no allocation.

The WGS-72 propagator selects near-Earth SGP4 below a recovered period of
225 minutes and SDP4 at or above that boundary. SDP4 includes solar and
lunar perturbations, half-day resonance for Molniya-type orbits and daily
resonance for geosynchronous orbits. Use the same SDK calls for both
branches. Ephemeris types 0 and 2 are accepted. The scan emits passes with
a set inside the search interval. Use `lap_sgp4_look` for pointing when
a satellite stays in view past the interval. The observer transform
uses WGS-84 and GMST with UTC as an approximation of UT1. Polar motion,
refraction, eclipse, terrain and Doppler retuning are outside the model.
The 20-second search grid can miss grazes shorter than one sample interval.
Crossings are refined to 0.05 seconds numerically. Orbit age and observing
conditions limit actual accuracy.

The host tests compare TEME position and velocity against `tcppver.out`
for resonant Molniya, geosynchronous and non-resonant GPS elements.
They also use an independent topocentric sweep.
[AIAA 2006-6753 verification cases](https://celestrak.org/publications/AIAA/2006-6753/)

The simulator test drives synthetic TLE files, position input and the simulator's HTTP and
radio fixtures. The test sources and their standalone CMake target are in
`apps/passes/tests`.
