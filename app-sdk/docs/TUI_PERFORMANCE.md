# Measuring TUI performance

Use the simulator to check layout and framebuffer parity with a fixed fixture.
Collect latency and CPU numbers on the board. Keep the board build, panel
geometry, orientation, power mode, and input sequence with each capture.

`perf reset` clears the rolling frame and input samples. Open the app from
HOME, wait for the splash to clear, and run `perf` for the opening-window
breakdown. Reset again and replay a fixed sequence of reviewed inputs for the
steady window. `frame_ms_p95` and `frame_ms_max` summarize recent UI-loop work.
`input_ms_p95` measures from the input timestamp to the end of the frame that
processed it. A zero can mean the window had no inputs. `heap` samples both
cores' busy percentages over its reporting interval and reports the since-boot
heap low points for internal, DMA and PSRAM. Run it once at rest and again
during the app workload. Issuing `heap` after a serial key series samples
the half-second after the series.

In the `open:` line, `first_present_us` measures the time from the router's
screen-switch request until the renderer publishes the first changed panel
rows. The first frame may show the splash. `body_present_us` measures the
time until the renderer publishes the screen body, with zero while the body
publication is pending. A store app can still be loading at that point.
These measurements end at framebuffer publication. Visible scanout depends
on the panel. Reopening the same router screen, cell-only sessions, and draws
into a slide backing buffer may lack a transition reading. The frame number,
total time, phase breakdown and task samples on that line describe the
longest frame in the first 120 frames. On developer builds, `tui trans`
shows recent screen changes and their worst-frame draw, raster and
writeback breakdown.

Keep app entry work short, and stage larger reads through the app's normal
worker or poll interface. Show the loading state with the data you already
have. In draw callbacks, reuse formatted or derived data until its inputs
change, and let the renderer compare the finished cells. Refresh pixel
surfaces when their real image data changes. Test transparency, text over
images, and the first body frame in each supported orientation.
