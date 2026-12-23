# What the board hears around it (API 2.18)

The listeners under EXPERIMENTS, as one list an app can read: `lap_hear_start`
asks for one kind, `lap_heard` copies what was heard. Receive only, with the
LoRa chip, and it needs `LAP_CAP_RADIO_RX`. [CALLS.md](CALLS.md#what-the-board-hears-api-218)
has short programs for these four calls.

| Call | What it does |
|---|---|
| `lap_hear_start(what)` | asks for one kind: `LAP_RX_OPENING`, or `LAP_RX_EBUSY` while someone else listens |
| `lap_hear_stop()` | stops what this app started; closing the app does the same |
| `lap_hear_status(&st)` | what runs, whether it is this app's, and in words how it goes |
| `lap_heard(what, out, max, size)` | copies the records of one kind, or of all with 0 |

| Kind | What comes | Figures |
|---|---|---|
| `LAP_HEAR_SENSORS` | weather stations, meters, your own tyres (LR2021 radio) | temperature, humidity, pressure, battery, level |
| `LAP_HEAR_SONDES`, `_SONDES_DFM` | weather balloons | place, height, climb, temperature |
| `LAP_HEAR_COLLARS` | hunting dogs' collars | place, battery, level; `text` says moving, on point, treed |
| `LAP_HEAR_PAGERS` | paging channels: `hz`, POCSAG or FLEX, how many pages | level |
| `LAP_HEAR_LORA`, `_ZWAVE`, `_WISUN` | nodes, with their time on the air in `text` | level |
| `LAP_HEAR_UAT` | aircraft on 978 MHz | place, height, speed, course, climb, level |
| `LAP_HEAR_MODES` | aircraft answering on 1090 MHz | level |
| `LAP_HEAR_P25` | channels of the P25 profile on the air; `text` has the NAC | level |
| `LAP_HEAR_SIGNALS` | the strongest signals from 300 to 1100 MHz; `count` stays 0 | level |

`has` says which figures a sender really sent. The others are 0, so ask first:

```c
int x, y;
if (h.has & LAP_HEARD_PLACE && lap_map_cell(h.lat, h.lon, &x, &y)) lap_put_str(x, y, h.name, LAP_UI_TEXT);
```

- Figures are metric. Show miles, feet and Fahrenheit unless the owner asked
  for metric, as the board's own screens do.
- `id` and `what` together say who it is. `count` goes up with each message:
  compare it with the last look to know that one came in, and `age_ms` when.
- The list stays after the listening stops, until the board restarts.
- One kind at a time: the board has one radio for this. The mesh stops while an
  app listens and comes back by itself. An experiment the owner started is
  never taken from him.
- A later firmware may hear kinds an app was not told of, in the list of all
  kinds and in `lap_hear_status`. Check `what` before using it as an index.
- A start can be refused after `LAP_RX_OPENING`: then `lap_hear_status` answers
  below 0 and `text` says why. Show it.
- The listeners are a module. A board that has never had it gets it from
  storage or the network at the first `lap_hear_start`; `lap_hear_status`
  answers `LAP_RX_ENODEV` when it cannot.
- Not given to apps: what a page said, and tyres that are not marked as the
  owner's.

In the simulator the senders are made up and keep the same beat every run.
`LSSIM_HEARD=none` refuses every start, `LSSIM_HEARD=busy` is a board whose
owner is running an experiment, `LSSIM_HEARD=newer` one that listens for a kind
the app was not told of.
