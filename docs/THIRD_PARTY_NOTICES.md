# Third-party components

LakeShark is licensed under GPL-3.0. Bundled components retain their copyright and license notices.

| Component | Notice location | Terms |
| --- | --- | --- |
| RTL-SDR and tuner drivers | `components/lakeshark/radio/COPYRIGHT.librtlsdr` and per-file headers | GPL-2.0-or-later |
| IMBE vocoder | `components/imbe_vocoder/COPYRIGHT` and per-file headers | GPL-3.0-or-later |
| Experimental Phase II decoder | `components/p25_phase2/README.md`, `COPYING` and per-file headers; OP25 by Max H. Parke, Graham J. Norbury and contributors | GPL-3.0-or-later, with retained mbelib ISC notices |
| NXDN decoder and test transmitter (parts of OP25 `nxdn.cc`, `nxdn_const.h`, `nxdn_tx_sb_impl.cc`, `p25p2_vf.cc` by Max H. Parke KA1RBI) | `components/lakeshark/apps/nxdn/NXDN.md` and `bench/fixtures/nxdn_gen.c` header | GPL-3.0-or-later |
| mbelib | `components/mbelib/COPYRIGHT` | ISC-style permission notice |
| DSD core and helpers | P25 source headers and `components/lakeshark/apps/p25/UPSTREAM.md` | ISC-style DSD permission notice and additional per-file helper notices |
| Mode S decoder | `components/lakeshark/apps/adsb/LICENSE.libmodes` and source headers | BSD-2-Clause, libmodes by Thomas Watson, derived from dump1090 by Salvatore Sanfilippo |
| VDL2 decoder (D8PSK burst sync, header check, block interleave, HDLC and AVLC and XID layouts: dumpvdl2 by Tomasz Lemiech; ACARS message layout: libacars by Tomasz Lemiech) | `components/lakeshark/apps/vdl2/UPSTREAM.md` | dumpvdl2 GPL-3.0-or-later, libacars MIT; the code is a port of the published layouts and constants, written for this firmware |
| Classic NFC cipher helpers | `components/lakeshark/nfc/nfc_classic.c` header and `LICENSE` | GPL-3.0-or-later; adapted from Flipper Zero firmware Crypto1 helpers |
| MeshCore and ed25519 | `components/meshcore/` notices and upstream notices | Preserve each component's license |
| libcarto, PMTiles and TUI library | Notices within their component directories | Preserve each component's license |
| CartoCore and Zstandard 1.5.7 (including FSE/HUF and xxHash) | `components/cartocore/upstream/NOTICE`, `LICENSE`, `PROVENANCE.txt` and `third_party/zstd/LICENSE` | CartoCore GPL-3.0-or-later; Zstandard BSD-3-Clause option |
| LR2021 radio programs (lr2021-re by Alex Beal: on-chip FFT and sweep, multi-channel LoRa scanner) | `components/lakeshark/board/lr2021_pram_image.h` and `lr2021_scan_image.h` headers | MIT |
| Codec 2, 700C mode (David Rowe and contributors), trimmed | `components/apps/modules/star_long/codec2/` with its `COPYING` | LGPL-2.1 |
| SX1262 I/Q method (sx1262-re by Jefferson Pimenta: the sign output of register 0x0587) | `components/lakeshark/board/sx126x_sign_iq.inc` header; the code is our own | MIT |
| Semtech LR2021 Patch RAM image (LR20xx driver v2.1.0) | `components/lakeshark/board/lr2021_semtech_pram.h` header | The Clear BSD License |
| Speech synthesis (Moonshine klatt-tts and g2p) | `components/klatt_tts/NOTICE` and `LICENSE` | MIT |
| Pronouncing dictionary | `components/klatt_tts/LICENSE.CMUdict` | CMU Pronouncing Dictionary BSD-style terms; the notice ships with binaries |
| Timings of fixed-code sub-GHz key formats | `components/apps/tui/subghz_keys.c` header and `LICENSE` | GPL-3.0; from Flipper Zero firmware `lib/subghz/protocols` |
| miniz inflate (host tests only; the board uses the copy in ROM) | `bench/vendor/miniz` headers | MIT |
| Readings of words for the voices (misaki by hexgrad: `us_gold.json`, `us_silver.json`) and the net for names (sanoTTS by Ampixa) | `components/lakeshark/audio/words/NOTICE` and `LICENSE.misaki.txt` | misaki Apache-2.0; sanoTTS net GPL-3.0-or-later |
| Small neural voice, runtime (nets and sound model of sanoTTS by Ampixa) | `components/lakeshark/audio/nvoice/NOTICE` and `LICENSE.sanotts-runtime.txt` | MIT; the voice files are separate downloads under GPL-3.0 |
| QR Code generator by Project Nayuki (LINK's phone code and apps) | `app-sdk/lib/qrcodegen.h` and `qrcodegen.c` headers | MIT |
| DM Sans outlines (the start-up lettering), copyright The DM Sans Project Authors | `components/apps/tui/ls_splash_mark.h` header | SIL OFL 1.1 |
| DejaVu fonts | `components/apps/tui/DEJAVU-LICENSE.txt` | Bitstream Vera and DejaVu terms |
| T-Display-P4 panel and touch sequences (RM69A10, HI8561, GT9895, HI8561 touch) | `components/lakeshark/board/ls_panel.c` and `ls_touch.c` headers | GPL-3.0; adapted from LILYGO_L cpp_bus_driver |
| Espressif and Waveshare components | Their component license files and source headers | Primarily Apache-2.0; retain nested notices |
| ESP-Hosted 2.12.9 (the Wi-Fi and Bluetooth link to the C6) | `managed_components/espressif__esp_hosted/LICENSE` and nested notices | Apache-2.0; bundled protobuf-c under its BSD terms |
| esp-serial-flasher 2.1.0 (C6 SETUP: writing the C6 from the P4) | fetched by `c6_setup/build.ps1` with its `LICENSE` | Apache-2.0 |
| Audio player and file iterator | Their component notices and source headers | Apache-2.0 |
| libssh 0.12.2 (the SSH terminal, through the david-cermak/libssh component) | `managed_components/david-cermak__libssh/libssh-mirror/COPYING` | LGPL-2.1 |
| H.264 decoder for LAKE TV (tinyH264, prebuilt in Espressif esp_h264 1.0.4) | `components/lakeshark/tinyh264/README.md`; the license ships in firmware packages as `licenses/LICENSE.tinyh264` | Apache-2.0 |
| Opus decoder for LAKE TV studio soundtracks (libopus 1.5.2, prebuilt decoder only) | `components/lakeshark/opus/README.md`; the license ships in firmware packages as `licenses/LICENSE.opus` | BSD-3-Clause |
| Garmin Atemos collar protocol (garmin-atemos by spicemank: checksum, field layout and coordinate residues, ported from `atemos/protocol.py` at 6d12372) | `components/apps/tui/experiments/LICENSE.garmin-atemos` | MIT |
| Signal identification pack, ISM device timings (rtl_433 by Benjamin Larsson and contributors, `src/devices/*.c` `r_device` tables) | `data/sigid/rtl433.txt` rows name their source file; generator `data/sigid/rtl433_rows.py` | GPL-2.0-or-later; files without an or-later grant are left out |
| CodeMirror 6 (the LakeShark Studio editor, bundled as `codemirror.js`) | `app-sdk/studio/web/vendor/CODEMIRROR-LICENSE.txt` | MIT |

See the component license files and source headers for complete terms. Firmware packages include third-party notices and corresponding source information.

The ESP32-C6 receive backend in c6_firmware/sdr/ls_c6_radio.inc adapts the dump engine, tuning and receiver calibration from ESPARGOS/esp-sdr at 3ab3b65 under GPL-3.0-or-later. See LICENSE and the source header for the files used.
