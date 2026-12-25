# App, module or firmware

Three places code can live. Most things are an app.

| | App (`.lap`) | Module (`.lsm`) | Firmware |
|---|---|---|---|
| Who writes it | anybody | whoever builds the firmware | the same |
| What it calls | the SDK (`lakeshark_app.h`), which stays the same between updates | anything in the firmware, by its internal name | anything |
| Runs on | every firmware with that API | only the build it was made with | |
| Lives in | internal storage or the card | internal storage; also read from `/sdcard/apps` | the app slot, which is nearly full |
| Costs the app slot | nothing | its export names and its proxy | all of it |
| First open | read and linked | read and linked once, or in the background after boot with `"preload"` | nothing to wait for |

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
- `preload`: read once HOME has been idle after boot. Not for a module with `init`.
- A module is never unloaded, so its statics live until the restart, as a
  built-in screen's do. They are in external memory: no static task, queue or
  DMA buffer.
- After an update without a network the module has to be fetched or be in
  `/sdcard/apps`. Keep in the firmware what cannot wait for that.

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
