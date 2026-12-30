# LTE cells (API 2.16)

The board's own search for LTE towers and its list of cells, for apps. It is
the search CELL WATCH and WARDRIVE use, and the list is the same one. Declared
in `include/lakeshark_app.h` under `LAP_API_216`. Example: `apps/towers`.

The search runs on an RTL-SDR on the board's USB, or on the board's own LR2021
when no RTL-SDR is plugged in. `RADIO` in CELL WATCH picks between them when
both are there. An app calls the same functions either way.

Receive only. The board listens to what every tower broadcasts to every phone:
sync, MIB and SIB1. No call transmits, and nothing here reads traffic, paging or
anything about a phone.

| Call | Does |
|---|---|
| `lap_cell_bands(out, max)` | the bands the search covers: number, range, EARFCNs, region. Its index goes into `lap_cell_start` |
| `lap_cell_start(band, hz, flags)` | searches one band, or with `LAP_CELL_ALL_BANDS` those of the region set in CELL WATCH, once or with `LAP_CELL_KEEP_GOING`; with `hz`, follows that one channel |
| `lap_cell_stop()` | stops this app's search |
| `lap_cell_status(&st)` | what it is doing, how far, how many cells, and how this app's last search ended |
| `lap_cell_serial()` | steps on every change to the list |
| `lap_cells(out, max, sizeof(out[0]), view)` | copies the list: newest, strongest or by channel; all, named, or marked to check |
| `lap_cell_levels(id, out, max)` | one cell's newest levels, oldest first |
| `lap_cell_check_text(id, bit, out, cap)` | one check mark in words |
| `lap_cell_operator(mcc, mnc, digits)` | an operator's name, or `""` |

## A whole search

```c
static lap_cell_t cells[64];
static uint32_t serial;
static int n;

static void enter(void) { lap_cell_start(LAP_CELL_ALL_BANDS, 0, LAP_CELL_KEEP_GOING); }

static void draw(void)
{
    if (lap_cell_serial() != serial) {
        serial = lap_cell_serial();
        n = lap_cells(cells, 64, sizeof(cells[0]), LAP_CELLS_BY_LEVEL);
    }
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    for (int i = 0; i < n && i < lap_rows(); i++) lap_put_str(0, i, cells[i].name, LAP_ATTR(LAP_CYAN, LAP_BLACK));
}
```

The manifest needs `.flags = LAP_CAP_RADIO_RX`.

## What a record holds

| Field | From | With |
|---|---|---|
| `hz`, `earfcn`, `band`, `pci`, `level_tenths`, `best_tenths` | sync and reference signals | RTL-SDR or LR2021 |
| `rb` (100 is 20 MHz), `ports` | MIB | RTL-SDR, or LR2021 on a strong cell; 0 until read |
| `net[]`, `area`, `cell_id`, `LAP_CELL_BARRED`, `LAP_CELL_TDD` | SIB1 | HIGH RATE with a HackRF: `LAP_CELL_NAMED` is set |
| `lat`, `lon` | GPS where it was strongest | `LAP_CELL_POS` |
| `looks`, `first_unix`, `last_unix`, `age_s` | the list | always |

HIGH RATE is a restart of the board that CELL WATCH offers. Apps do not run in
it; the names it reads are in the list afterwards.

Levels are close to dBm for the gain in use, but the receivers are not
calibrated: compare cells with each other.

The LR2021 hears the middle 513 kHz of a carrier and the RTL-SDR all of the
1.4 MHz the search uses, so on the LR2021 a cell has to be a few dB stronger to
be found.

## New and gone

`lib/lap_visits.h` compares a place with the last time you were there. A cell's key can be its channel and
PCI, its level `level_tenths`. Say a cell is gone only when its band was searched to the end: keep the bands
your search finished and answer for them in `looked()`. Where a tower stands comes from
bearings taken at two places or more: `lib/lap_cross.h` says where they meet.

## Rules

- `lap_cell_start` returns at once. `LAP_CELL_WAITING` means the receiver is
  still in other hands: WARDRIVE's own cell search steps aside for an app.
- One radio does one thing at a time. Close `lap_rx_*` on it before a search.
- On the LR2021 a search shares the chip with MeshCore: messages that have to go
  out pause it for a moment, and none are received while it listens.
- Following a channel gives a few levels a second. File them with
  `lap_bearing_add` while the user turns, and the map says where the tower is.
- `LAP_CELL_KEEP_GOING` picks up again by itself when the dongle comes back;
  `ended` says why it paused.
- Closing the app stops the search. A service (`LAP_CAP_SERVICE`) keeps it.
- The list is shared and read only: an app cannot clear it or a check mark.
- `lap_cells` copies through PSRAM, 184 bytes a cell while it runs. The search
  and the list cost an app nothing: they are the board's.

## Saved drives

WARDRIVE's drives are files an app reads with `lap_sd_*`:
`/sdcard/wardrive/*.csv` (WigleWifi-1.6: Wi-Fi, Bluetooth and named LTE cells)
and `*.gpx`. What the watchers hear live is in `lap_seen_*`.

## On the PC

`lssim` answers with eight made-up cells on six channels, one look every
400 ms, whose levels swing with `heading=`. `cellrx=0` unplugs the dongle.
Nothing is received.

## Regions and survey files

`lap_cell_start(LAP_CELL_ALL_BANDS, 0, 0)` follows the profile selected in
CELL WATCH. The app API uses the windows common to both receivers. The first
eleven indices stay fixed and index 11 adds B29. A profile skips a narrower
window if a wider window already covers it. An app can still request a single
window by index.

## CSV rows for an app log

Include `lib/lap_cell_csv.h` to write rows from `lap_cells` to an app file.
Pass a null cell to write the column names. Each row ends in CRLF. A short
buffer returns zero. This example takes an open file and a snapshot the app
already holds.

```c
static bool write_cells(int fd, const lap_cell_t *cells, int count)
{
    char line[192];
    for (int i = -1; i < count; i++) {
        size_t n = lap_cell_csv_row(line, sizeof(line), i < 0 ? NULL : &cells[i]);
        if (!n || lap_file_write(fd, line, n) != (int)n) return false;
    }
    return true;
}
```

Rows omit coordinates. Broadcast identifiers can still reveal an approximate
location. The app list includes older cells. Use the CELL WATCH survey files
for visit boundaries and band coverage.

## Offline LTE analysis with the source tree

`lib/lap_lte.h` declares a source library. Link the C files `lap_lte`,
`lte_looks`, `lte_sync`, `lte_resample`, `lte_fft`, `lte_mib` and `lte_code`
in `components/lakeshark/apps/cell` with the math library. The CELL module
and host tests use these sources. This interface needs the full source tree.

Allocate `lap_lte_workspace_size()` bytes and a separate `lte_looks_t`.
Call `lap_lte_recording(&result, iq, pairs, rate, workspace, bytes, cancel, arg)`
on one complete, channel-centred CU8 recording at 1.92 or 2 to 20 MS/s.
A false return means invalid input or cancellation. On success, read
`lte_looks_cell(&result, i)` for successive indices starting at zero until
it returns NULL. Require `mibs >= 2` before using bandwidth or antenna ports.
For isolated 1.92 MS/s bursts, call `lte_looks_begin` once per channel and
`lte_looks_add` for each independent burst in timestamp order.

See [short LTE recordings](LIBRARIES.md#short-lte-recordings) for offline analysis.

### Independent C6 bursts

Keep the acquisition time of each burst on the radio clock. A 16,380-pair
burst at 16 MS/s spans 1,023.75 microseconds. LTE primary sync repeats every
5 milliseconds, so change the capture phase between bursts. Leave gaps
between their timestamps even if the reads finish close together.

Convert each signed I,Q burst with `lap_lte_c6_cu8(iq, pairs, bytes, capacity)`.
The output takes two bytes per pair. A zero result means invalid input.
Otherwise the result is the gain relative to full scale after both DC offsets
are removed. The helper uses a common gain to preserve the relative amplitude
of the I and Q lanes. Check for clipping before conversion.

Use `lte_resample_u8` to extract the 1.92 MS/s centre channel. Add
`lte_resample_input_position(0, 16000000) / 16.0` microseconds to the
timestamp before calling `lte_looks_add`. For level comparisons subtract
20 times the base-10 logarithm of the product of both conversion gains
from the reported dBFS. Read the resampler gain before reusing its workspace.
Use the original wide samples for system information outside the centre channel.
