# T-Display-P4 installation

Use the LilyGO T-Display-P4 with the 4.1-inch RM69A10 AMOLED, 568 x 1232 resolution and 16 MB flash.

Both radio variants, SX1262 and LR2021, use this image and build. The firmware identifies the chip at start.

The expanded layout gives each app 5.75 MiB. The web installer is for fresh installs. Existing boards need the data-preserving USB utility. An ordinary Wi-Fi update cannot move partitions.

## Keep existing files and settings

Use the matching ZIP with Python 3.11+ and esptool 4.12.0 on a trusted PC. Close any serial console. Start at Home, connect P4U, extract the ZIP and open a terminal in it. Replace COM3 with the board port. From source, use tools/tdp4_slots.py and pass --build build_tdp4_u. These commands support the universal image on a revision 1.x, unencrypted 16 MiB T-Display-P4. Finish pending trials first.

    python -m pip install esptool==4.12.0
    python tdp4_slots.py status --port COM3
    python tdp4_slots.py migrate --port COM3

If a migrate or update is cut off, write the saved backup back with restore. If a module ever keeps booting instead of LakeShark, home clears the boot records so the board starts LakeShark in slot 1:

    python tdp4_slots.py restore --port COM3 --image "%USERPROFILE%\Documents\LakeShark-Slots\private\flash-<sha256>.bin"
    python tdp4_slots.py home --port COM3

Use migrate once on the legacy two-slot board. For later expanded USB upgrades use update. The utility verifies the full device, makes a private backup under Documents/LakeShark-Slots/private, retains the bootloader, settings and PHY, copies SPIFFS and the crash partition, stages the known good firmware for rollback and switches the partition table last. Keep power connected until verification and the reboot finish. These backups contain credentials. Protect them. After an interruption use the backup from this device for USB recovery. Never flash the table by itself.

## On-device library

Open **User → Games → Modules** on the LR. The slot 2 panel shows the resident module above the files in portrait and to their left in landscape. Select a file in **SD /modules** to review its project name, build, size and the first 12 hexadecimal digits of its SHA-256 checksum.

### Everyday use

| Action | Result |
| --- | --- |
| Open | Restart into the resident module. The guest must leave its trial pending so a reset returns to LakeShark. |
| Save | Make a verified SD copy while keeping the resident in flash. Repeating Save checks the existing copy. |
| Unpin | Allow a swap or park. The resident stays installed. |
| Pin | Lock the resident again. The choice persists across restarts. |
| Load + Pin | Check the selected file, archive and verify the outgoing module, and install the selected one. Launch remains a separate action. |
| Park | Save the resident to SD, verify the copy, then invalidate its flash header to free slot 2. It does not securely erase flash. |
| Rescan | Refresh the card list. Use it after changing the card or if Home has just finished a firmware trial. |

**To switch modules**, unpin the current one, tap the new file and choose **Load + Pin**. To switch back, repeat with the archived file. To keep the same module available for frequent use, leave it pinned and use Open. Repeated launches do not reinstall it.

The arrows point toward SD while the library backs up your old module. They reverse when the LR reads a replacement. During flash writes the row of # marks fills from left to right. Wait for **Installed and pinned** before opening it. You can always cancel a review before installation begins.

If the screen says **Reserved**, wait for LakeShark to finish its startup checks and press **Rescan**. If **Load + Pin** is missing because the current module is pinned, choose **Cancel**, then **Unpin** in the slot panel. **Park** has a separate confirmation. You only need Park when you want the slot empty.

### What belongs on the card

Place trusted, uncompressed ESP32-P4 native guest images in the **/modules** folder at the root of a mounted card. Save creates this directory if needed. Use simple filenames of up to 95 printable ASCII characters ending in .bin. The library shows up to 64 files. Regular SDK .lap apps stay in /apps. Game files, settings and saves stay in their existing folders.

The library checks chip family, chip revision, project ID, image boundaries, ESP checksum and SHA-256 digest. It rereads the chosen file after confirmation. If the original archive is missing, the library writes a temporary file, syncs it, checks its contents, renames it and verifies the final copy. Keep power and the card connected through completion. A bad or unwritable archive stops the swap. A damaged archive with the same name must be moved aside before saving a new copy.

A digest detects corruption. It cannot establish who wrote a module. Native firmware runs with full access to the board and card. Only install trusted code. The original T-Display Half-Life engine is recognized by project name. Community projects use lsmod_ followed by 1 to 15 lowercase letters, digits or underscores, target the same hardware and leave the trial unconfirmed. Never use full-device, merged flash or bootloader images as guests.

**For module authors** build with PSRAM enabled, including startup initialization, even for a tiny diagnostic. This LR uses hex PSRAM at 200 MHz. A guest built without PSRAM can disable its controller clocks and crash the next warm boot into LakeShark. Use the example sdkconfig.defaults in the source kit. Test the return to Home on the target hardware before distributing a module. The file check cannot verify this runtime behavior.

### Modules from the store

STORE has a **MODULES** shelf on boards that can load them. **Get** downloads a module into /modules on the card over Wi-Fi and checks its signature and SHA-256 before the file gets its name. **Load** opens the library, where the file goes through the same checks as one you copied by hand. The store page on the site offers the same list, and with the board connected over USB its Install button has the board do the download. Remove deletes the file from the card and leaves slot 2 alone.

A listing is a folder with a module.json and the image. `python app-sdk/modules.py --key STORE.pem --out SITE_DIR DIR` checks the image, signs it and writes apps/modules.json with the files next to it. The fields are described at the top of that script.

### Recovery and updates

The library operates on the expanded T-Display AMOLED layout when LakeShark is confirmed in ota_0. Once an update has passed its startup checks, the previous LakeShark copy in slot 2 is a spare and a module can load over it. Unknown applications and pending trials stay protected. When a Wi-Fi update finds a module in slot 2, pinned or not, UPDATE asks before it touches the slot. **Park** saves a verified copy to SD and carries on with the install, and **Keep** leaves both the module and the current build in place.

A normal system update can move LakeShark into slot 2. **Move to slot 1** in the slot panel copies the running build to slot 1 and restarts there, and after its startup checks Modules can load your app back from the card. While a module occupies slot 2 there is no second LakeShark recovery image. Keep your private USB backup. The library does not move partitions, alter the bootloader or schedule a guest boot during a swap.

An interrupted write may leave slot 2 empty. After returning to Home, reload a verified SD copy through Modules. The writer invalidates the old image header first and writes the replacement header sector last. A readback mismatch invalidates that header again. Keeping a module pinned protects it against routine replacement. It is not an access control mechanism for untrusted code.

## USB module library

LakeShark occupies ota_0. One native image can occupy ota_1. A trusted guest runs as a trial and must leave it unconfirmed so a reset returns to LakeShark. Guest firmware has full device access. Use ordinary .lap apps on SD whenever possible. Native guests need an ESP32-P4 image, matching chip revision and hardware, an ESP-IDF project name of lsmod_ and 1 to 15 lower-case letters, digits or underscores, and an appended SHA-256 digest. The existing lakeshark_hl_tdp4 image is also recognized. The native tile is for the AMOLED panel. Game data and saves stay on SD.

    python tdp4_slots.py list
    python tdp4_slots.py pin --port COM3 --image module.bin
    python tdp4_slots.py park --port COM3 --replace HASH_PREFIX

Pin keeps the image resident and prevents Wi-Fi updates from reusing its slot. To swap, pin a new trusted image with --replace and the current 12-character digest prefix from status. The previous module is verified and archived under Documents/LakeShark-Slots/modules. Park frees the slot for OTA. The PC retains the archive. With a guest resident there is no second LakeShark recovery image. For a USB update the utility temporarily parks the guest, verifies a fallback and boots a trial. After ota_0 is confirmed, pin the archived module again with the displayed replacement prefix. The library and private backup directory can be relocated together via --library.

The old game setup and old firmware bundles expect different offsets. Do not use them after migration. Use a matching slot-aware installer. Avoid generic full flashes on a populated board.

## Build

T-Display-P4 builds use ESP-IDF 5.5.4 with the patches checked by `bench/patch-idf.ps1` (see `bench/IDF554.md`). In an exported IDF shell:

```sh
idf.py -B build_tdp4 -D SDKCONFIG=build_tdp4/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/t_display_p4.defaults" build
```

For the TFT version (HI8561, 540 x 1168), add the TFT profile after the AMOLED one. The screen is laid out around the front camera:

```sh
idf.py -B build_tdp4_tft -D SDKCONFIG=build_tdp4_tft/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/t_display_p4.defaults;boards/t_display_p4_tft.defaults" build
```

The Wi-Fi and Bluetooth configuration wants ESP-Hosted 2.12.9 firmware on the C6. See [The C6 radio firmware](#the-c6-radio-firmware) below: the P4 updates its C6 from an image on the SD card, with no cable.

## Connect and flash

With the display facing up and USB-C ports toward you, connect the right-hand port beside the power switch, marked P4U. It appears as a CH343 serial device.

For a fresh installation built from source only, which overwrites internal files and boot records, use

```sh
idf.py -B build_tdp4 -D SDKCONFIG=build_tdp4/sdkconfig -p YOUR_PORT flash
```

The P4 images use these offsets:

| Image | Offset |
| --- | --- |
| `bootloader/bootloader.bin` | `0x2000` |
| `partition_table/partition-table.bin` | `0x8000` |
| `lakeshark.bin` | `0x10000` |
| `storage.bin` | `0xb90000` |
| `ota_data_initial.bin` | `0xfa0000` |

Use the generated `build_tdp4/flasher_args.json` for the complete installation, including OTA data initialization. Back up existing data before a full installation. Do not use a fixed application offset for later updates: the running app can be in either of two slots.

## Updates over WiFi

Single-slot firmware from 2.8 or earlier needs a separate full backup and conversion. The migration tool rejects that layout.

Connect to Wi-Fi in LINK, open HOME > SYSTEM > UPDATE, then choose CHECK and INSTALL when a newer build is available. If a module is in slot 2, UPDATE offers to park it on the SD card first. Updates are signed. If the new build fails to start, the board returns to the previous build. SET > DEVICE > Check for updates selects Daily or Off. Daily checks show a NEW tag on SYSTEM and UPDATE.

See [Updates and calls](TDP4_UPDATES_AND_CALLS.md) for the update steps and SD call archive.

## The C6 radio firmware

The P4 reaches Wi-Fi and Bluetooth through the on-board ESP32-C6. LakeShark puts its own C6 firmware on it: **ESP-Hosted 2.12.9 with the Wi-Fi monitor forwarder** (`c6_firmware/net/`), which WIFI WATCH, TAP and WIFI SURVEY need for frame capture. The P4 writes it to the C6 over the board's own link, so you need no cable and no adapter.

It installs itself. A minute after the board starts on Wi-Fi, it checks the C6. If the C6 runs anything else (the factory firmware, or the stock ESP-Hosted image), a C6 RADIO banner appears, the board downloads the signed image from `data.terminalbay.com/c6/` to the card, writes it and restarts. Keep power connected while it runs. It tries at most twice per board.

To run it yourself: HOME > SYSTEM > UPDATE > C6 RADIO FW > UPDATE, or `c6 update auto` in TERMINAL. Without Wi-Fi, copy [ls_c6_net.bin](https://data.terminalbay.com/c6/ls_c6_net.bin) (1,212,672 bytes, also `c6_firmware/net/network_adapter.bin`) to the card as `/lakeshark/c6/ls_c6_net.bin` first.

The board checks the image (size, SHA-256 and the C6 target), writes the C6's spare slot, restarts the C6 and confirms the new version. A failed check or write leaves the old C6 image active. `c6 mon 8` counts the frames the C6 forwards.

If the co-processor link fails, current builds keep running with wireless features unavailable. Older builds may report a transport timeout:

```
E (7589) transport: Init event not received within timeout, Resetting myself
```

**Recovery only: when the C6 link is dead**

The cable is only for a C6 that no longer answers, so the steps above cannot run. The C6 is not on a USB port: the left-hand USB-C is charge only, and the C6 has a dedicated UART header. You need a **3.3 V USB-to-UART adapter**. The C6's own BOOT and RESET buttons put it into download mode.

1. Flash LilyGO's `coprocessor_download_mode` program over P4U and wait for `Coprocessor preparation completed` ([source](https://github.com/Xinyuan-LilyGO/lilygo_device_driver_example/tree/main/main/examples/coprocessor_download_mode)). It overwrites LakeShark on the P4.
2. Wire RX to adapter TX, TX to adapter RX and GND to GND. Leave 3.3V unconnected.
3. Hold C6 `BOOT`, press and release `RESET`, release BOOT, then:

```sh
esptool.py -c esp32c6 -p YOUR_ADAPTER_PORT -b 460800 write_flash \
  0x0     c6_firmware/bootloader.bin \
  0x8000  c6_firmware/partition-table.bin \
  0xd000  c6_firmware/ota_data_initial.bin \
  0x10000 c6_firmware/network_adapter.bin
```

4. Flash LakeShark back onto the P4 over P4U and power-cycle. A good link logs `ESP-Hosted co-processor link: up (0)`.

## First signal

Open HOME > SYSTEM > RADIOS and check the LORA row. If it says LR2021 parked, the board found the chip and mesh is off. You can leave mesh off. The SDR status on HOME refers to an external receiver.

Return to HOME and open SIGNALS > FALLS. Tap RADIO to select the LR2021, then BAND to pick a range where you expect a signal. New rows show the power the receiver saw on each sweep. A short transmission can fall between sweeps.

If RADIOS says No chip detected, check which radio module your board has. If you use an external SDR, plug it in and select it under RADIO in FALLS.

## First app

With a microSD card in the board, open HOME > SYSTEM > STORE. If STORE is offline, tap WI-FI IN LINK, join a network, then return to SYSTEM and open STORE again. Pick an app, tap GET and wait for OPEN. Tap OPEN to run it.

## Controls

HOME opens the app list. Touch controls and the detachable keyboard provide navigation. The display rotates automatically; F11 rotates it from the keyboard. SET opens on Volume, Brightness, Mute, Screen lock and Rotate lock. Its DISPLAY, SOUND and DEVICE menus hold the theme, Daylight mode, font, sounds, voice, keyboard and update settings.

Open LINK to manage Wi-Fi and the Flipper Bluetooth connection. It has WI-FI, BLUETOOTH, SURVEY and DRONES tabs. On WI-FI, SCAN lists nearby networks, JOIN connects to the selected one, MANUAL accepts a network name, and SAVED joins the strongest saved network in range. Password entry starts hidden; SHOW PASSWORD and HIDE PASSWORD switch visibility. A network is saved once it connects.

LakeShark keeps up to eight saved networks and moves to another saved network when one disappears. K selects a saved network, FORGET removes it and LEAVE disconnects. On BLUETOOTH, SCAN searches for a LakeShark Flipper head.

The `wifi` console command does the same from TERMINAL or USB: `wifi status|list|scan|add <ssid> [pass]|join <ssid> [pass]|connect|forget <ssid>|all|leave`. From a PC, `python bench/lswifi.py --port COM7 add "My Net"` prompts for the password, so it never appears on the command line.

Choosing a receiver in the Flipper app opens its corresponding P4 screen. POCSAG uses the FM pager page.

RADIOS > ANTENNA selects internal or MMCX1. The choice is kept after reboot. Attach a suitable antenna before confirming MMCX1. After a reboot, external transmit use needs confirmation again.
