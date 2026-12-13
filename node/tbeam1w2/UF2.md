# UF2 install (fw 0.12.0, GitHub issue 37)

Adafruit TinyUF2 runs on the T-Beam 1W / 1W2 (board `lilygo_ttgo_tbeam_1w`, added upstream 2026-06 by Linar Yusupov, first released in TinyUF2 0.36.0). With it, a node update is a file dropped on a USB drive. No esptool and no web flasher are needed.

## How TinyUF2 works on the ESP32-S3

- TinyUF2 is two parts:
  - **Bootloader:** a second-stage bootloader at 0x0. It is ESP-IDF's, with TinyUF2's own `bootloader_start.c`.
  - **Drive app:** the "TBEAMBOOT" drive app, in the `uf2` factory slot at 0x810000.
- The partition table is `ports/espressif/partitions-16MB-ota4MB.csv`:

  | Name | Type | Offset | Size |
  |---|---|---|---|
  | nvs | data nvs | 0x9000 | 20 KB |
  | otadata | data ota | 0xE000 | 8 KB |
  | ota_0 | app | 0x10000 | 4 MB |
  | ota_1 | app | 0x410000 | 4 MB |
  | uf2 | app factory | 0x810000 | 256 KB |
  | ffat | data fat | 0x850000 | 7872 KB |

- A dropped `.uf2` goes into **ota_0** only:
  - every block must carry family `0xc47e5767` (ESP32-S3), or it is skipped;
  - a block's target address is its offset inside ota_0;
  - when the file is done, TinyUF2 points otadata at ota_0 and restarts.
- A drop never touches nvs, otadata (except that last step), ota_1, ffat, the bootloader or the table. So the node's settings survive a drag and drop.
- There are three ways in:
  1. **From the app:** restart with the reset hint `0x11F2`, using `esp_reset_reason_set_hint(0x11F2)` and then `esp_restart()`. The bootloader starts the drive app and clears the hint. CircuitPython uses the same call. The node's `uf2` command and SETTINGS > DEVICE > UF2 MODE do this.
  2. **BOOT button:** press reset, then press BOOT (GPIO0) while the LED (GPIO18) is lit, within 1 s. Holding BOOT through the reset opens the ROM download mode instead.
  3. **Blank otadata:** a blank or broken otadata also starts the drive app (the factory slot).
- The 1W board in TinyUF2 has no double-reset entry.
- Every power-on waits 1 s with the LED lit for the BOOT press. That second is the price of TinyUF2.
- The drive shows `INFO_UF2.TXT` and the board ID `ESP32S3-TBeam_1W-v1.1`, and draws "Put UF2 firmware on TBEAMBOOT Vol" on the OLED.

## What the node changed to run both ways

- `partitions.csv` is now TinyUF2's table, byte for byte. `test/run_uf2_test.py` builds both with IDF's `gen_esp32part.py` and compares them. The old table was IDF's single-app-large one: nvs 24 KB, phy_init, factory app at 0x10000.
- The app sits at 0x10000 either way (ota_0 now). It is 1.39 MB, and ota_0 holds 4 MB.
- IDF would flash the app to the factory slot (0x810000). `CMakeLists.txt` moves it back to 0x10000.
- IDF's blank `ota_data_initial.bin` is replaced by `otadata_ota0.bin`, which has sequence 1 and so boots ota_0. Without it, an IDF bootloader with a blank otadata would start a TinyUF2 left in its slot instead of the node.
- NVS keeps its offset (0x9000) and shrinks from 24 KB to 20 KB, which is 5 pages.
  - A well-used node had 198 live entries. 5 pages hold 504, with one page kept free.
  - Moving from 0.11.0 or older with a **full** flash loses the old sixth NVS page (now otadata). Settings kept there go back to defaults once. That page can hold PAD settings, the BLE identity key and app prefs.
  - To keep them, use `uf2/node_images.py nvs`. It reads the old 24 KB NVS (or a whole flash dump) and writes the same keys as a 20 KB NVS. Every key is read back and compared. The Wi-Fi driver's `nvs.net80211` cache is left out: the node keeps Wi-Fi in RAM, and IDF's generator would add STA entries of its own. Flash the parts on their own, so the migrated NVS goes in at 0x9000.
  - An app-only flash (0x10000) keeps the old table. It works as before, and `uf2` then says "old layout".
- phy_init is gone. The node never used it: PHY calibration lives in NVS.
- ffat (7.8 MB) and ota_1 are unused for now. They are room for Wi-Fi OTA or card-less storage later.
- Nothing in the firmware looks for "factory".

| Install | Bootloader | Table | App | UF2 MODE |
|---|---|---|---|---|
| web flasher / esptool full image (`-full.bin` at 0x0) | IDF's | TinyUF2's | ota_0 | "NONE": no TinyUF2 in its slot |
| TinyUF2 + node (`-uf2-install.bin`, or TinyUF2's combined.bin then a drop) | TinyUF2's | TinyUF2's | ota_0 | reboots into the drive |
| old 0.11.0 full flash, then only the new app at 0x10000 | IDF's | old | factory 0x10000 | "OLD MAP" |

## UF2 MODE on the node

- `uf2` on the console, or SETTINGS > DEVICE > UF2 MODE (OK, then OK again within 4 s, on "SURE?"):
  - stops the job, saves the settings, shows "UF2 MODE" on the OLED;
  - restarts with hint 0x11F2.
- `uf2 info` prints `OK uf2 ready tinyuf2 <ver> boot=tinyuf2|idf app=0x10000`.
- When TinyUF2 is not there, the node says so and does not restart:
  - `ER uf2: TinyUF2 is not installed (the uf2 slot at 0x810000 is empty); install it once: UF2.md`;
  - on the old layout, `ER uf2: no uf2 slot: this flash has the old layout ...`;
  - the SETTINGS row reads NONE or OLD MAP, and OK gives a toast.
- With TinyUF2 in its slot under IDF's bootloader (the drive app was installed, then a full image went over the bootloader), the hint is ignored:
  - the node boots again within a second and finds its own request still pending (RTC memory, under 2.5 s);
  - it then points otadata at the uf2 slot and restarts once more, the way IDF does it.
  - TinyUF2 points otadata back at ota_0 after a drop. Without a drop, that board stays a drive until one is dropped.

## Build

`idf.py build` runs `uf2/node_images.py build`, which writes into `build/`:

- `lakeshark-node-tbeam1w2-<v>.bin`: the app, for 0x10000 (ota_0)
- `lakeshark-node-tbeam1w2-<v>.uf2`: the app for a TinyUF2 drive. It is made by Microsoft's `uf2conv.py` (MIT, vendored in `uf2/` with its families list and licence) with `-c -b 0x0 -f 0xc47e5767`, as tinyuf2 and SoftRF do.
- `lakeshark-node-tbeam1w2-<v>-full.bin`: bootloader, table, otadata (ota_0) and app, written once at 0x0
- `otadata_ota0.bin`

The `.uf2` is then read back by the script's own parser. A mismatch fails the build. It checks:

- the magics, the family flag and ID on every block;
- 256-byte payloads, block numbers and count, and targets from 0;
- that the payload is byte-identical to the `.bin` and the tail of the last block is zeros;
- that the table matches TinyUF2's layout and the app fits ota_0.

`python uf2/node_images.py check FILE.uf2 --bin APP.bin` runs the same check by hand.

Tests: `python test/run_uf2_test.py`. It runs the checker on good and broken files, the otadata CRC (IDF's known value), the table against TinyUF2's CSV, and the install merge. Then it checks the real build's files.

## Installing TinyUF2 once

TinyUF2's binaries are not in this repo. The script fetches the release and checks its sha256 against GitHub's asset digest:

    python uf2/node_images.py install --download 0.36.0 --app build/lakeshark-node-tbeam1w2-0.12.0.bin -o node-uf2-install.bin
    esptool --chip esp32s3 --port COMx write-flash 0x0 node-uf2-install.bin

- The image is TinyUF2's `combined.bin` (bootloader, its table, its drive app at 0x810000), with the node app at 0x10000 and otadata on ota_0.
- Before merging, the script checks that the zip's table is the layout above.
- Flashing it erases nothing else. NVS stays, unless the old layout's sixth page is in the way: see above.
- After this, every update is a drag and drop.

Another way, with TinyUF2's own files: flash its `combined.bin` at 0x0. The board comes up as TBEAMBOOT, because otadata is blank. Drop `lakeshark-node-tbeam1w2-<v>.uf2` on it.

To go back to plain IDF, flash `-full.bin` at 0x0. TinyUF2's drive app stays in its slot until it is erased. `uf2` still works through the otadata path described above.

## Web flasher card (draft, not deployed)

> **LakeShark Node 0.12.0 for T-Beam 1W2: UF2 ready**
> The node now uses TinyUF2's flash layout. Flash it once here, and updates after that can be drag and drop:
> - Have TinyUF2 (or want it)? Flash "Node + TinyUF2" once. From then on: SETTINGS > DEVICE > UF2 MODE (or `uf2` on the console), a TBEAMBOOT drive appears, drop the new `.uf2` on it.
> - Just the node: flash "Node" as before.
> - Coming from 0.11.0 or older: the full flash moves settings to the new layout; a few may go back to their defaults once.
> - Every power-on with TinyUF2 waits one second with the LED lit: press BOOT then to open the drive.

## Reply to issue 37 (draft, plain text, not posted)

    Thanks, good idea. Node 0.12.0 for the T-Beam 1W2 now uses TinyUF2's own partition layout (partitions-16MB-ota4MB.csv), so the same app image runs from the web flasher and from a TinyUF2 drop.
    Each release will carry lakeshark-node-tbeam1w2-<version>.uf2 (uf2conv.py -c -b 0x0 -f 0xc47e5767, checked back against the .bin at build time), next to the .bin and a full image.
    On the node, SETTINGS > DEVICE > UF2 MODE (or the uf2 console command) restarts into TinyUF2 with the 0x11F2 reset hint, and says so plainly when TinyUF2 is not installed.
    For a board without TinyUF2 yet there is a one-time image with TinyUF2 0.36.0 plus the node; after that, updates are drag and drop.

## What is proven

- **Host** (`test/run_uf2_test.py`, 35 checks pass):
  - the `.uf2` round trip, and the checker catching broken files;
  - the otadata CRC;
  - the table matching TinyUF2's byte for byte;
  - the install merge with a stand-in zip;
  - the NVS move;
  - the real build's files.
- **Board** (T-Beam 1W2):
  - the old 0.11.0 flash was backed up whole;
  - it was moved to this layout with the NVS migrated (23 keys);
  - `uf2` and `uf2 info` answer "not installed" and stay up;
  - SETTINGS > DEVICE > UF2 MODE shows NONE with its hint, and OK gives "NO TINYUF2 YET".
- **Board with TinyUF2 0.36.0** (release zip sha256 823d5e38..., checked):
  - **Install image:** `node_images.py install --zip` wrote it at 0x0. The node booted under TinyUF2's bootloader, and `uf2 info` said `ready tinyuf2 0.36.0 boot=tinyuf2`.
  - **Restart into TinyUF2:** `uf2` restarted the board into the drive (hint 0x11F2). TBEAMBOOT appeared (33 MB; INFO_UF2.TXT: TinyUF2 0.36.0, board ID ESP32S3-TBeam_1W-v1.1), with USB 303A:8368 and TinyUF2's CDC port.
  - **Drag and drop:** a new build's `.uf2` copied to the drive was written to ota_0. ota_0 read back byte-identical to the new `.bin`. otadata was back on ota_0 and the node booted. All 24 NVS keys were kept.
  - **IDF-bootloader fallback:** IDF's bootloader went back at 0x0, with TinyUF2's drive app left in its slot. `uf2 info` said `boot=idf`.
    - `uf2` restarted, the hint was ignored, and the node found its own request. It pointed otadata at the uf2 slot and restarted, and TBEAMBOOT came up.
    - A second drop wrote ota_0 (byte-identical again), and TinyUF2 pointed otadata back at ota_0.
  - **SETTINGS > DEVICE > UF2 MODE:** READY, then OK, SURE?, OK opened the drive (fallback path). A third drop brought the node back.
  - **Install image wipes NVS:** TinyUF2's `combined.bin` is 0xFF over NVS (0x9000-0xE000), so writing the install image from 0x0 erases settings.
    - For a node that already has settings, flash the parts instead: TinyUF2's bootloader at 0x0, its table at 0x8000, `otadata_ota0.bin` at 0xE000, the node app at 0x10000, and `tinyuf2.bin` at 0x810000. Or back up and rewrite 0x9000 (0x5000 bytes).
