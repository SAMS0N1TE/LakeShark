# App, module or firmware

Three places code can live. Most things are an app.

| | App (`.lap`) | Module (`.lsm`) | Firmware |
|---|---|---|---|
| Who writes it | anybody | whoever builds the firmware | the same |
| What it calls | the SDK (`lakeshark_app.h`), which stays the same between updates | anything in the firmware, by its internal name | anything |
| Runs on | every firmware with that API | only the build it was made with | |
| Lives in | internal storage or the card | internal storage; also read from `/sdcard/apps` | the app slot, which is nearly full |
| Costs the app slot | nothing | its export names and its proxy | all of it |
| First open | read and linked | read and linked once, or in the background on idle HOME with `"preload"` | nothing to wait for |

- **App** when the SDK can do it. When it nearly can, add the call.
- **Module** for a built-in screen that needs the firmware's insides and no timing.
- **Firmware** for interrupts, DMA buffers, static task memory, code that runs
  with the flash cache off, what must work from boot, and the screens that
  mend a board whose storage does not read (DIAG, SETTINGS, WIRELESS, UPDATE).

## Making a module

Its entry in `components/apps/modules/modules.json`:

```json
{ "id": "gps",
  "srcs": ["components/apps/tui/screens/ext/scr_gps.c"],
  "screens": ["ls_scr_gps"],
  "syms": ["ls_gps_page"],
  "preload": true }
```

- `screens`: what HOME opens. The firmware keeps a small stand-in under the
  same name and loads the module on the first open.
- `syms`: functions the firmware still calls in it, each with a stub in
  `components/apps/tui/ls_mod_stubs.c`. A stub for something that polls must
  answer "nothing" and never load the module.
- `preload`: link in the background once HOME has been idle after boot. An
  early open can still read and link the module on demand. A preloaded module
  cannot have `init`.
- `pack`: store a shorter LZ4 block when it saves at least one eighth of the
  stripped ELF. The module loader verifies the stored file, expands it in
  PSRAM and frees the compressed buffer before linking. For a timing check,
  compare open-to-first-frame and the `mod` log's read and link times. Link
  time includes unpacking.
- `unload` names the release check or is `true` for an idle screen with no
  cleanup. Use `stays` for permanent modules. Module statics are in PSRAM.
  Keep static task storage, queue storage and DMA buffers in internal RAM.

## Installing modules offline

The build stages the exact module files under `storage_root/apps` and puts
that directory in `storage.bin` for a fresh install. Keep the matching module
files with the app image. For an existing installation, use the USB console
to send each changed file with `mod put ID`, `mod data BASE64` (up to 192 file
bytes per line) and `mod end`. Start with the largest reductions when replacing
an almost full set. `mod end` checks the size and SHA-256 against the installed
firmware before writing to `/spiffs/apps`. Reboot and check `mod` with the
card out and Wi-Fi off. Use `storage.bin` only when setting up fresh storage,
since flashing it replaces the partition's existing contents.

STORE already opens through PACKS. Its backend now lives in that same module,
with the semaphore storage and console registration in firmware. PACKS can
preload on idle HOME and stays loaded once the STORE worker has started.

T-Display universal builds without C++ exceptions put the Klatt synthesizer
in `speech.lsm`. Its worker tries the internal copy at startup and retries
when speech is requested. The existing idle preload can link it too. The
worker initializes the voice tables before synthesis, and the module stays
loaded. The speech queue, audio output and voice selection remain available
through the same SDK calls. Check the first request as well as a warm one
with `say time Ready` before comparing synthesis times.

## Checking it without a firmware build

```text
python bench/tools/module_check.py                    every module
python bench/tools/module_check.py gps,fm             these two
python bench/tools/module_check.py --fix              also mend include paths
python bench/tools/module_check.py --since REV        and the firmware's own files changed since REV
```

It needs a folder from any earlier firmware build (`--build DIR`) for the
board compiler and its flags. The PC build finds headers in more folders than
the board's does and has every symbol, so a source that works in the
simulator can still fail there. This finds a fast-memory function in a module,
a header the board cannot see, and anything its compiler refuses. A missing
symbol only shows when the module is linked, which `build_modules.py` does.
