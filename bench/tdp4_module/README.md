# T-Display P4 native module self-test

This example targets the revision 1.x LR. From this directory with ESP-IDF 5.5.4 active, run `idf.py -DIDF_TARGET=esp32p4 app`. Copy only `build/lsmod_selftest.bin` to `/modules` on the card. Flashing this project as a whole would replace the LakeShark boot layout.

Open **User → Games → Modules**, unpin the resident if needed and select the new file. Review its details, then choose **Load + Pin**. **Open** boots the diagnostic once. It prints two messages on the serial console and resets to LakeShark after about two seconds. The display may stay blank during that time. Leave the trial unconfirmed so Home starts on reset. Keep PSRAM startup enabled even for this small example.

See [the on-device library guide](../../docs/TDP4_FIRST_FLASH.md#on-device-library) for recovery and trust details. Run these tests from the checkout root with GCC and Python on PATH.

    python bench/tests/test_module_ui.py
    python bench/tests/test_sd_native.py bench/tdp4_module/build/lsmod_selftest.bin
    python bench/tests/test_tdp4_slots.py

The companion `bench/patches/tdp4-xash3d-installer.patch` applies to the `install_tdisplay.py` script in the separate T-Display Xash3D checkout. It recognizes the exact tested launcher images. A rebuild with a new digest needs its own verification before being added to the installer.
