# Capabilities

What LakeShark does, and how well each part has been shown to work. One row
per feature in one table: the apps registered on HOME, the decoders inside
them, and the apps in `app-sdk/apps`.

Host test results are from a run of `ebe6719c3`: 652 of 652
registered host tests passed, and 13 of 13 SDK script tests.
125 rows, 2 Planned, 4 Implemented, 53 Bench-verified, 43 Hardware-verified, 21 RF-verified, 2 Regression-tested.

## Levels

Each row carries the highest level it has evidence for. Nothing is rounded up:
a feature with no evidence is Implemented at most.

| Level | Meaning |
|---|---|
| Planned | Not in the firmware yet |
| Implemented | In the build, with no test or board result behind it |
| Bench-verified | Host tests pass against synthetic, reference or simulated input (`bench/tests`, `lssim`) |
| Hardware-verified | Ran on a board and the screen, driver or radio chip did what it should, without a real signal proving it |
| RF-verified | Real signals were received or sent and decoded or measured, ideally against a second radio |
| Regression-tested | RF-verified, and a real capture is checked in and replayed by the host tests |

Evidence is a host test (`bench/tests`), a repo document, or a bench
note. A bench note is an entry in the maintainer's bench log, which is not
in the repo. Where a row names a test it is run by
`bench/verify.ps1 -Level host`. Host tests do not prove reception. The boards
column lists where the evidence was gathered; `host` means no board result
exists. A level applies to the whole row: where only part of a feature has
evidence the row says what is missing.

Board names: TDP4 SX1262 and TDP4 LR2021 are the T-Display P4 with that LoRa
chip, NANO is the ESP32-P4-NANO.

## Features

| Feature | Area | Level | Boards | Evidence |
|---|---|---|---|---|
| [P25 Phase 1 follow and voice](docs/apps/P25.md) | RADIO | RF-verified | TDP4 LR2021, TDP4 SX1262 (alone or with RTL-SDR) | host: [test_p25_acquisition](bench/tests/test_p25_acquisition.c), [test_p25_controls](bench/tests/test_p25_controls.c) and 55 more; conventional VHF C4FM voice measured on air ([P25_VOICE.md](docs/P25_VOICE.md)); trunked control channel on LR2021: 7275 TSBKs in 2.5 min, 0 CRC errors (bench note); conventional VHF voice decoded on LR2021, 0 gaps in 30 s (bench note); live frames clean 84 to 86 percent at a strong site and 18 to 20 percent at a weak one; the real-call replay check (`bench/p25_voice_check.py`) uses captures that are not in the repo; the SX1262's own 1-bit I/Q on 154.785 MHz: 193 voice frames, speech heard (bench note) |
| [P25 Phase II control channel and grants](docs/apps/P25.md) | RADIO | RF-verified | TDP4 LR2021 | host: [test_p25_phase2](bench/tests/test_p25_phase2.cpp), [test_p25_phase2_cs16](bench/tests/test_p25_phase2_cs16.c) and 3 more; Phase II system control channel decoded on air, talkgroup list with grants, BCH ok about 65 percent (bench note) |
| [P25 Phase II voice follow](docs/apps/P25.md) | RADIO | Bench-verified | host | host: [test_p25_p2_follow](bench/tests/test_p25_p2_follow.c); grant following tested on public recordings; the voice channel was never followed on air; off after restart |
| [DMR decode (inside P25)](docs/TDP4_DECODERS.md) | RADIO | Hardware-verified | TDP4 LR2021 | host: [test_dmr](bench/tests/test_dmr.c), [test_dmr_calls](bench/tests/test_dmr_calls.c) and 6 more; DMR watcher fed on the LR2021 path while the P25 DMR page is open, 14 percent of one core (bench note); FEC vectors come from upstream encoders; no DMR burst has been decoded from air |
| [RECEIVER NFM](docs/apps/FM.md) | RADIO | RF-verified | TDP4 LR2021 | host: [test_fm_am](bench/tests/test_fm_am.c), [test_fm_hf](bench/tests/test_fm_hf.c) and 25 more; 159.075 MHz fire dispatch received cleanly on LR2021, 4 transmissions in 5 min (bench note) |
| [RECEIVER AM, SAM, USB, LSB, CW, DSB](docs/apps/FM.md) | RADIO | Hardware-verified | TDP4 LR2021 | host: [test_hf_demod](bench/tests/test_hf_demod.c); HF mode plumbing checked on the board (bench note); no real HF or SSB signal was heard (night, muted) |
| [WFM broadcast, RDS, airband and CB scan](docs/apps/FM.md) | RADIO | Hardware-verified | TDP4 SX1262 with RTL-SDR | host: [test_wfm_rds](bench/tests/test_wfm_rds.c), [test_air_scan](bench/tests/test_air_scan.c), [test_fm_bcast](bench/tests/test_fm_bcast.c); WFM stream from the RTL-SDR at 507 kB/s for 4 min with no stall (bench note); stereo, RDS, airband and CB were never received on a board; LR2021 cannot do WFM |
| [POCSAG pagers](docs/POCSAG_NATIVE_STREAM.md) | RADIO | RF-verified | TDP4 LR2021, TDP4 SX1262 (alone or with RTL-SDR) | host: [test_pocsag](bench/tests/test_pocsag.c), [test_pocsag_iq](bench/tests/test_pocsag_iq.c) and 5 more; LR2021 and an RTL-SDR on 152.600 MHz for 3 min: both 33 frames, 12 pages (bench note); 8 min A/B narrow vs wide I/Q: 51 and 52 frames, 0 errors (bench note); a HackRF decoded the same 14 pages as the RTL-SDR; the SX1262's own 1-bit I/Q beside the LR2021 on 152.600 MHz for 1 min, VHF antenna: both 9 frames, 3 pages, codeword errors 28 and 0 (bench note) |
| [FLEX pagers](docs/apps/FM.md) | RADIO | Hardware-verified | TDP4 LR2021 | host: [test_flex](bench/tests/test_flex.c); FLEX page ran on the LR2021 I/Q path at 152.600 and 929.6125 MHz, about 6 min, 0 pages (bench note); HackRF at about 1 m, 433.500 MHz, TX VGA 0 and 8, amp off: 18 of 18 generated pages decoded in 3 counted passes, 0 codeword errors (bench note); decodes a bench-generated signal sent by a HackRF; no page has been decoded from a real transmitter |
| [ACARS](docs/apps/FM.md) | RADIO | Hardware-verified | TDP4 LR2021 | host: [test_acars](bench/tests/test_acars.c), [test_acars_am_chain](bench/tests/test_acars_am_chain.c); LR2021 I/Q path on 131.550 MHz, 25 syncs in 5 min (noise rate), 0 messages (bench note); about 22 min on 131.550, 130.025 and 129.125 MHz, 0 messages, 0 bad CRCs, 152 syncs (noise rate) (bench note); HackRF at about 1 m, 433.500 MHz, TX VGA 0 and 8, amp off: 15 of 15 generated messages decoded, 0 bad CRCs (bench note); decodes a bench-generated signal sent by a HackRF; no ACARS message has been decoded from a real aircraft |
| [VDL2 (D8PSK ACARS and positions)](components/lakeshark/apps/vdl2/VDL2.md) | RADIO | Bench-verified | host | host: [test_vdl2](bench/tests/test_vdl2.c), [test_rx_vdl2](bench/tests/test_rx_vdl2.c); decodes host-generated bursts only (96 percent at 20 dB SNR); no real VDL2 signal and no board run yet |
| [APRS](docs/apps/FM.md) | RADIO | Bench-verified | host | host: [test_aprs](bench/tests/test_aprs.c), [test_aprs_mode_action](bench/tests/test_aprs_mode_action.c); the dual-LR loopback bench decoded 0 of 5 packets after a chip clock change, cause open; no off-air packet recorded |
| [AIS](docs/apps/FM.md) | RADIO | Bench-verified | host | host: [test_ais](bench/tests/test_ais.c), [test_lssim_ais](bench/tests/test_lssim_ais.c); needs an RTL-SDR or HackRF attached to the board; the LR2021 receiver does not offer it, so neither RF pass below could run it |
| [SAME weather alerts](docs/apps/FM.md) | RADIO | Bench-verified | host | host: [test_same](bench/tests/test_same.c), [test_same_notice](bench/tests/test_same_notice.c); NFM tuned to 162.55 MHz and streamed; no weather broadcast or SAME alert was received |
| [SSTV pictures](docs/apps/FM.md) | RADIO | Bench-verified | TDP4 LR2021 | host: [test_sstv](bench/tests/test_sstv.c); decoder on over NFM at 144.500 and 145.800 MHz, 2 min each, 0 syncs, 0 pictures (bench note); HackRF Robot 36 at about 1 m, 433.500 MHz, VGA 0, 2 passes: VIS read, 79 and 39 of 240 rows, wrong colours, 0 pictures, audio drops 16 to 280 (bench note); no picture has decoded on the board; the host test passes on the same generator; audio drops rose while decoding, cause open |
| [ADS-B 1090 MHz](docs/apps/ADSB.md) | RADIO | RF-verified | TDP4 LR2021 | host: [test_adsb_cpr](bench/tests/test_adsb_cpr.c), [test_adsb_desk](bench/tests/test_adsb_desk.c) and 9 more; LR2021 decoded real aircraft (no count recorded) (bench note); LR2021 FIFO drain and list fixes checked on the board (bench note); 0 aircraft with indoor antennas |
| [UAT 978 MHz](docs/apps/EXPERIMENTS.md) | RADIO | Hardware-verified | TDP4 SX1262 with RTL-SDR | host: [test_uat](bench/tests/test_uat.c), [test_exp_uat](bench/tests/test_exp_uat.c); stable 3 min at 2.083 Msps beside ADS-B, 0 UAT syncs (bench note); no UAT frame was decoded |
| [FREQS lists, banks and import](docs/apps/FREQS.md) | RADIO | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_freqs](bench/tests/test_freqs.c), [test_freqs_desk](bench/tests/test_freqs_desk.c) and 16 more; frequency packs fetched and listed on both boards (bench note) |
| [FALLS waterfall](docs/apps/FALLS.md) | RADIO | RF-verified | TDP4 LR2021 | host: [test_falls_display](bench/tests/test_falls_display.c), [test_falls_qol_ui](bench/tests/test_falls_qol_ui.py) and 10 more; HackRF transmission at 910.525 MHz painted in the LR2021 I/Q waterfall, 125 kHz span (bench note); the wide 576k route pegs core 0 for other tasks |
| [FALLS signal identify](docs/apps/FALLS.md) | RADIO | Regression-tested | TDP4 LR2021, TDP4 SX1262 with RTL-SDR | host: [test_sigid](bench/tests/test_sigid.c); identified a MeshCore advert as LoRa on both boards (bench note); real LR2021 captures of a MeshCore advert (910.525 MHz, SF7, 62.5 kHz) and of the board's own noise pulses are checked in with 3.3.0 and classified by the test ([sigid_meshcore_advert_910525_sf7_bw62k5.iq16](bench/fixtures/sigid_meshcore_advert_910525_sf7_bw62k5.iq16)) |
| [CELL WATCH](docs/apps/CELL_WATCH.md) | RADIO | Hardware-verified | TDP4 SX1262 with RTL-SDR, NANO with HackRF | host: [test_cell_core](bench/tests/test_cell_core.c), [test_cell_monitor](bench/tests/test_cell_monitor.c) and 17 more; monitor ran on the RTL-SDR indoors, 0 cells (bench note); a one-shot HackRF capture decoded a real LTE cell (PCI 371) on the NANO; the monitor mode found 0 plateaus |
| [MESH (MeshCore)](docs/apps/MESH.md) | RADIO | RF-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_mesh_backend](bench/tests/test_mesh_backend.cpp), [test_mesh_desk](bench/tests/test_mesh_desk.c) and 7 more; adverts, group text and relay against upstream MeshCore on a T-Beam Supreme ([MESHCORE.md](components/meshcore/MESHCORE.md)); direct message reached the gateway; reply received at -47 dBm, 11.5 dB SNR (bench note); LR2021 sent to the SX1262 board over the air (tx=1, rx=1 at 910.525 MHz) (bench note); routing beyond one relay hop not shown; transmit is off by default |
| [LORA LABS](docs/apps/LORA_LABS.md) | RADIO | RF-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_labs_limits](bench/tests/test_labs_limits.c), [test_labs_numbers](bench/tests/test_labs_numbers.c) and 13 more; HUNT caught SX1262 MeshCore adverts and real Zigbee networks on channels 11, 20 and 25 (bench note); LoRaWAN frames from a real gateway or device not recorded |
| [EXPERIMENTS loramon, carrier, burst, survey](docs/apps/EXPERIMENTS.md) | RADIO | RF-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_exp_loramon](bench/tests/test_exp_loramon.c); loramon read a SX1262 MeshCore advert (SF7, 108 B, SNR 13.75); known 33 ms bursts measured 32 to 34 ms (bench note) |
| [EXPERIMENTS other trials](docs/apps/EXPERIMENTS.md) | RADIO | Hardware-verified | TDP4 LR2021 | host: [test_experiments](bench/tests/test_experiments.c), [test_exp_aviation](bench/tests/test_exp_aviation.c) and 8 more; all 13 trials start on the board (bench note); lr433 decoded 0 in 10 min on both boards; radar locks, real motion not tested; iridium 0 bursts indoors; dfm17 and aviation need a signal |
| [EXPERIMENTS RS41 radiosonde](docs/apps/EXPERIMENTS.md) | RADIO | Bench-verified | host | host: [test_rs41](bench/tests/test_rs41.c), [test_lssim_rs41](bench/tests/test_lssim_rs41.c); no sonde decoded |
| [SUB-GHZ record, decode and replay](docs/apps/SUBGHZ.md) | RADIO | Regression-tested | TDP4 LR2021, TDP4 SX1262 | host: [test_subghz_file](bench/tests/test_subghz_file.c), [test_subghz_nrz](bench/tests/test_subghz_nrz.c) and 28 more; CC1101 2-FSK replay received by the on-board RTL-SDR with the payload and CRC intact (bench note); Flipper transmitted, LR2021 recorded and replayed, Flipper decoded Princeton: 4 of 4 keys; FSK 10 of 10 frames exact (bench note); the captured RF is checked in and classified by the host test ([cc1101-fsk-ch2-t99.md](bench/fixtures/cc1101-fsk-ch2-t99.md)); OOK replay acceptance stays open; not tried on a real remote; on the SX1262's own I/Q a 2-FSK test word from a second board was recorded and decoded, an OOK one recorded but not decoded (bench note) |
| [FILES SD browser](docs/apps/FILES.md) | RADIO | Hardware-verified | TDP4 LR2021 | host: [test_files_menu_fit](bench/tests/test_files_menu_fit.py), [test_files_safety](bench/tests/test_files_safety.c); PLAY in the music folder, PLAY of a calls WAV and COPY on the board (bench note); exFAT card support has no board result |
| [MUSIC player and recorder](docs/apps/MUSIC.md) | RADIO | Hardware-verified | TDP4 LR2021 | host: [test_music_analysis](bench/tests/test_music_analysis.c), [test_music_backend](bench/tests/test_music_backend.c) and 16 more; real notes shown, seek applies in under 0.6 s (bench note); WAV only, MP3 is off in the build |
| [MIX-RF keyboard radios (CC1101, nRF24)](docs/apps/MIXRF.md) | RADIO | Hardware-verified | TDP4 SX1262 with keyboard board | host: [test_mixrf_control](bench/tests/test_mixrf_control.c), [test_mixrf_field](bench/tests/test_mixrf_field.c), [test_mixrf_qol_ui](bench/tests/test_mixrf_qol_ui.py); the keyboard board's radios stay parked until MIXRF opens and the LR2021 bus stays clean (bench note); no CC1101 or nRF24 receive or transmit result has been recorded |
| [NFC](docs/apps/NFC.md) | RADIO | Hardware-verified | TDP4 SX1262 with keyboard board | host: [test_nfc_a](bench/tests/test_nfc_a.c), [test_nfc_classic](bench/tests/test_nfc_classic.c) and 4 more; Classic 4K card read, all 256 blocks (bench note); other card families not tested |
| [DRONES Remote ID](docs/apps/DRONES.md) | RADIO | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_drone_watch](bench/tests/test_drone_watch.c), [test_drone_watch_find](bench/tests/test_drone_watch_find.c) and 4 more; interaction check passed on both boards (SX 92 of 92, LR 78 of 78) (bench note); no real drone or Remote ID frame was seen |
| [DIGI FT8 FT4 WSPR](docs/apps/DIGI.md) | RADIO | Hardware-verified | TDP4 LR2021, NANO dual LR2021 | host: [test_digi_engine](bench/tests/test_digi_engine.c), [test_digi_ftx](bench/tests/test_digi_ftx.c) and 2 more; FT8 self-test 4 of 4 in 7.2 s on the board (bench note); built-in test source decoded 5 messages in 3 slots on the board; the IDLE1 task watchdog warned during a 14 s decode (bench note); needs an HF receiver; one LR2021 sent FT8 and the other decoded it at +8.4 dB on the NANO, no band signal received |
| [METERS (US ERT)](apps/METERS.md) | RADIO | RF-verified | TDP4 LR2021 | The board received one reading at 912.600 MHz. The host tests cover [ERT decoding](../bench/tests/test_meters.c) and [controls](../bench/tests/test_meters_qol_ui.py). |
| [METERS (EU WM-BUS)](apps/METERS.md) | RADIO | Hardware-verified | TDP4 LR2021 | Switching regions started mode T at 868.950 MHz. The receiver waited for a frame length and reported no valid frames. Switching back resumed ERT. |
| TIME MACHINE | RADIO | Hardware-verified | TDP4 LR2021, TDP4 SX1262 with RTL-SDR | host: [test_tmach_clip](bench/tests/test_tmach_clip.c), [test_tmach_qol_ui](bench/tests/test_tmach_qol_ui.py) and 4 more; clips and rewind verified on both boards (bench note) |
| RADIO (receiver head) | RADIO | Bench-verified | host | host: [test_rx_head](bench/tests/test_rx_head.c); receiver head for the NANO |
| [SWEEP nearby signals](docs/apps/SWEEP.md) | RADIO | RF-verified | TDP4 LR2021 | host: [test_sweep](bench/tests/test_sweep.c), [test_sweep_find](bench/tests/test_sweep_find.c) and 5 more; 3 min soak on the board saw 12 Apple Find My and 1 Tile tracker advertisements (bench note); a watchdog reset after 763 s was reported; no camera, plate reader or body camera hint seen |
| RF SURVEY | RADIO | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_rfsurvey](bench/tests/test_rfsurvey.c), [test_rfsurvey_qol_ui](bench/tests/test_rfsurvey_qol_ui.py); GPS wait key and COMPASS interplay verified on the boards (bench note); no heat map built from a real drive |
| [COMPASS FIND beacon direction finding](docs/apps/COMPASS.md) | RADIO | RF-verified | TDP4 SX1262 with RTL-SDR | host: [test_df](bench/tests/test_df.c), [test_df_band](bench/tests/test_df_band.c) and 4 more; Flipper beacon heard on channel 2 at -63 dBm; the RTL-SDR saw the board's own adverts at 910.525 MHz (bench note); bearing accuracy needs a person turning with a beacon outdoors |
| [FOX HUNT bearing lines and fix](docs/apps/COMPASS.md) | RADIO | Bench-verified | host | host: [test_fox](bench/tests/test_fox.c), [test_fox_qol_ui](bench/tests/test_fox_qol_ui.py); least-squares fix not tested on a board |
| [WARDRIVE](docs/apps/WARDRIVE.md) | FIELD | RF-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_wd_atlas](bench/tests/test_wd_atlas.c), [test_wd_gps](bench/tests/test_wd_gps.c) and 4 more; drive logged, 287 km at a median 66 mph; Wi-Fi, BLE and GPS records kept (bench note); weak-fix speed hiding fixed in rc7 but not board-tested |
| [PARTY](docs/apps/PARTY.md) | FIELD | RF-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_party_core](bench/tests/test_party_core.c), [test_party_proto](bench/tests/test_party_proto.c) and 2 more; voice both ways over GFSK (LR to SX correlation 1.00, SX to LR 0.94); 32 KB file SX to LR byte-identical in 40 s (bench note); FLRC between two LR2021 boards not tried |
| [NOTES](docs/apps/NOTES.md) | FIELD | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_notes](bench/tests/test_notes.c), [test_notes_qol_ui](bench/tests/test_notes_qol_ui.py) and 2 more; SAVE inserts the map line with no new panic on the LR2021 (bench note) |
| [COMPASS](docs/apps/COMPASS.md) | FIELD | Hardware-verified | TDP4 SX1262 | host: [test_compass](bench/tests/test_compass.c), [test_compass_accuracy](bench/tests/test_compass_accuracy.c) and 9 more; cardinal direction check and a confirmed rotating dial (bench note); at rest held 1.3 degrees over 94 s, 0 glitches (bench note); field accuracy not calibrated; some owners report it pointing opposite |
| [MAP](docs/apps/MAP.md) | FIELD | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_map](bench/tests/test_map.c), [test_map_failed_view](bench/tests/test_map_failed_view.py) and 33 more; a state map opened: 5,745 tiles to zoom 13, 21 place names drawn (bench note); pan probes passed 6 of 6 on the LR2021 card map and 6 of 6 on the SX1262 world map (bench note); aircraft mini map watchdog stays open |
| [TILES offline map regions](docs/apps/TILES.md) | FIELD | Bench-verified | host | host: [test_tiles_open](bench/tests/test_tiles_open.c), [test_tiles_qol_ui](bench/tests/test_tiles_qol_ui.py) and 3 more |
| [GPS fix, satellites and GPX track](docs/apps/GPS.md) | FIELD | RF-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_gps_nmea](bench/tests/test_gps_nmea.c), [test_gps_qol_ui](bench/tests/test_gps_qol_ui.py) and 3 more; 71 checksum-valid NMEA sentences, 11 satellites in view, no fix indoors (bench note); fixes held on a 287 km drive (bench note); drive recording acceptance stays open |
| [DIAG health, error log and crash reports](docs/apps/DIAG.md) | SYSTEM | Hardware-verified | TDP4 LR2021 | host: [test_diag_desk_ui](bench/tests/test_diag_desk_ui.py), [test_diag_qol_ui](bench/tests/test_diag_qol_ui.py) and 12 more; forced panic and watchdog hang were saved to the crash log (bench note); watchdog hangs leave no core dump; the SD remount fix has no board result |
| [ROUTINES when-this-do-that rules](docs/apps/ROUTINES.md) | SYSTEM | Bench-verified | host | host: [test_rt_lang](bench/tests/test_rt_lang.c), [test_rt_engine](bench/tests/test_rt_engine.c), [test_rt_examples](bench/tests/test_rt_examples.c) and [test_rt_svc](bench/tests/test_rt_svc.c); not run on a board yet |
| [TERMINAL on-board console](docs/apps/TERMINAL.md) | SYSTEM | Hardware-verified | TDP4 LR2021 | host: [test_terminal_qol_ui](bench/tests/test_terminal_qol_ui.py), [test_ls_term](bench/tests/test_ls_term.c) and 2 more; ran heap, TAB completion and crumb log (bench note) |
| [UPDATE over Wi-Fi (signed)](docs/apps/UPDATE.md) | SYSTEM | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_update_qol_ui](bench/tests/test_update_qol_ui.py), [test_ls_ota_core](bench/tests/test_ls_ota_core.c) and 2 more; OTA gate passed on the SX1262 board, 3.3.0 to a dev build, 0 failed starts (bench note); OTA gate passed on both boards, 2.23.2 to 3.0.0 (bench note) |
| [RTL_TCP network SDR (rtl_tcp server)](components/apps/tui/rtltcp/RTL_TCP.md) | SYSTEM | Hardware-verified | TDP4 LR2021 (LR2021 and RTL-SDR sources), TDP4 SX1262 (its own I/Q) | host: [test_rtltcp](bench/tests/test_rtltcp.c); LR2021 source over Wi-Fi at 250 kS/s: 502 kB/s for 30 s, worst second 461 kB, longest gap 119 ms, 0 dropped bytes; HackRF tone at 433.500 MHz found 27 Hz off at 53 dB over the floor (bench note); no third-party client was run and no real FM station was received on the RTL-SDR; above about 800 kB/s the board drops; tone continuity was not re-checked after the send batching; the SX1262's own I/Q over Wi-Fi at 125 kS/s for 16 s: 0 lost pairs, a LoRa SF12 test packet from a second board dechirped 49 dB over the median against 11 dB for noise (bench note) |
| [SET display, sound, power and clock](docs/apps/SET.md) | SYSTEM | Bench-verified | host | host: [test_set_async](bench/tests/test_set_async.c), [test_set_qol_ui](bench/tests/test_set_qol_ui.py) and 8 more |
| [RADIOS power and antenna](docs/apps/RADIOS.md) | SYSTEM | Bench-verified | host | host: [test_radios_antenna](bench/tests/test_radios_antenna.c), [test_radios_qol_ui](bench/tests/test_radios_qol_ui.py) and 4 more |
| [LINK Wi-Fi, Bluetooth and Flipper](docs/apps/LINK.md) | SYSTEM | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_link_qol_ui](bench/tests/test_link_qol_ui.py), [test_wifi_ap_pass](bench/tests/test_wifi_ap_pass.c) and 14 more; Flipper transfers verified edge for edge, 8 files at two frequencies (bench note); save after join is untested on hardware |
| BOOT LOG | SYSTEM | Bench-verified | host | host: [test_bootlog_qol_ui](bench/tests/test_bootlog_qol_ui.py), [test_ls_bootlog](bench/tests/test_ls_bootlog.c) |
| PINS add-on wiring | SYSTEM | Implemented | host | meant for the NANO; no host test names this app and no board result is recorded |
| STORE signed apps | SYSTEM | Hardware-verified | TDP4 LR2021 | host: [test_store_qol_ui](bench/tests/test_store_qol_ui.py), [test_lssim_store_open](bench/tests/test_lssim_store_open.c), [test_lap_registry](bench/tests/test_lap_registry.c); all 8 signed store builds open on 2.23.2 with valid signatures (bench note) |
| PACKS frequency data | SYSTEM | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_packs_qol_ui](bench/tests/test_packs_qol_ui.py), [test_fault_packs](bench/tests/test_fault_packs.c) and 3 more; `packs` and `packs near` work on both boards (bench note) |
| LOCKER and CHAT | SYSTEM | Bench-verified | host | host: [test_locker_qol_ui](bench/tests/test_locker_qol_ui.py), [test_net_apps_qol_ui](bench/tests/test_net_apps_qol_ui.py) |
| Pocket lock and PIN | SYSTEM | Implemented | host | no host test names the lock page |
| HackRF receive on the LR2021 board | SYSTEM | RF-verified | TDP4 LR2021 with HackRF | host: [test_hackrf_decim](bench/tests/test_hackrf_decim.c), [test_hackrf_radio](bench/tests/test_hackrf_radio.c) and 2 more; POCSAG on 152.600 MHz decoded the same 14 pages as an RTL-SDR in the same window (bench note); P25 decode on a HackRF was not verified; the LR-only build has USB host off |
| RTL-SDR receive | SYSTEM | RF-verified | TDP4 SX1262 with RTL-SDR | host: [test_iq_app_control](bench/tests/test_iq_app_control.c), [test_iq_control_preemption](bench/tests/test_iq_control_preemption.c) and 11 more; P25 at a weak site decoded about 94 percent of frames clean (bench note); a first boot after flashing sometimes fails to enumerate the dongle |
| USB host, USB network and boot | SYSTEM | Bench-verified | host | host: [test_usb_autoreboot_pref](bench/tests/test_usb_autoreboot_pref.c), [test_usb_boot_retry](bench/tests/test_usb_boot_retry.c) and 12 more; USB boot enumeration stays open |
| Call archive and recorder | SYSTEM | Hardware-verified | TDP4 LR2021 | host: [test_call_archive](bench/tests/test_call_archive.c), [test_call_archive_idle](bench/tests/test_call_archive_idle.c) and 2 more; PLAY of a calls WAV verified on the board (bench note) |
| Speech (say) | SYSTEM | Hardware-verified | TDP4 SX1262 | host: [test_speech_engine](bench/tests/test_speech_engine.c), [test_speech_level](bench/tests/test_speech_level.c); first sample in 3 to 23 ms, synthesis about 0.15 of real time idle and 0.45 with ADS-B receiving, no extra underruns (bench note); natural-sounding TTS is not in the build |
| Touch, keyboard and shell UI | SYSTEM | Hardware-verified | TDP4 SX1262 with keyboard board, TDP4 LR2021 | host: [test_tui_box_glyphs](bench/tests/test_tui_box_glyphs.c), [test_tui_button_centre](bench/tests/test_tui_button_centre.c) and 36 more; keyboard confirmed on hardware (bench note) |
| HOME, app registry and options | SYSTEM | Bench-verified | host | host: [test_home_layout](bench/tests/test_home_layout.c), [test_home_qol_ui](bench/tests/test_home_qol_ui.py) and 12 more |
| Audio, haptics, power and sensors | SYSTEM | Bench-verified | host | host: [test_audio_drop_accounting](bench/tests/test_audio_drop_accounting.py), [test_audio_pcm_ring](bench/tests/test_audio_pcm_ring.c) and 21 more |
| [Observation catalog and SigMF export](docs/OBSERVATION_CATALOG.md) | SYSTEM | Bench-verified | host | host: [test_observation_catalog](bench/tests/test_observation_catalog.py), [test_observation_export](bench/tests/test_observation_export.c) and 3 more |
| [USER .lsapp screens](docs/apps/USER.md) | USER | Bench-verified | host | host: [test_userapp](bench/tests/test_userapp.c) |
| [DETECTOR rules](docs/apps/DETECTOR.md) | USER | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_detector_app](bench/tests/test_detector_app.c), [test_notify_policy](bench/tests/test_notify_policy.c); DETECTOR 3.3 opens and the HOLD fix checked on the boards (bench note); no drone, aircraft or camera rule has been seen firing on air |
| [Native .lap app loader](app-sdk/README.md) | USER | Hardware-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_lap_aircraft](bench/tests/test_lap_aircraft.c), [test_lap_api](bench/tests/test_lap_api.c) and 43 more; signed apps loaded from the store on a release build (bench note); on the SX1262's own I/Q DISSECT read a 2-FSK test word from a second board at 4,801 baud, sent at 4,800, and showed a CC1101 transmitter on 433.198 MHz (2,400 baud) as FSK, its rate within 0.2 percent from DISSECT 1.2.1 on (bench note; host: [test_sx_sign_wide](bench/tests/test_sx_sign_wide.c)); BURST SCOPE and TAP not tried on it |
| [LakeShark Desktop and lsterm](bench/docs/desktop-ethernet.md) | USER | Hardware-verified | NANO | host: [test_desk_host](bench/tests/test_desk_host.py), test_desk_viewer and 6 more; lsterm panel opened over USB serial on the NANO (bench note); desktop layout checked on the NANO and through lsweb (bench note) |
| [BLE BEACON](app-sdk/apps/ble_beacon/app.json) | SDK apps | Bench-verified | host | host: [test_ble_peripheral.py](app-sdk/tests/test_ble_peripheral.py) |
| [BLE EXPLORER](app-sdk/apps/ble_explorer/README.md) | SDK apps | RF-verified | TDP4 LR2021 | host: [test_ble_explorer_app](bench/tests/test_ble_explorer_app.c), [test_ble_explorer_flow](bench/tests/test_ble_explorer_flow.c) and 5 more; scan listed real device names, read a printer over GATT (MTU 247) and decoded a WeChat probe (bench note) |
| [BOARD GAMEPAD (BLE HID)](app-sdk/apps/board_gamepad/app.json) | SDK apps | Bench-verified | host | host: [test_ble_hid_input](bench/tests/test_ble_hid_input.c), [test_ble_hid_report](bench/tests/test_ble_hid_report.c) and 2 more |
| [BUGHUNT](app-sdk/apps/bughunt/README.md) | SDK apps | Hardware-verified | TDP4 LR2021 with RTL-SDR | host: [test_bughunt_core](bench/tests/test_bughunt_core.c), [test_bughunt_ids](bench/tests/test_bughunt_ids.c) and 2 more; DUAL mode opens both radios, POINT reads -6 to -8 dB on 881.5 MHz (bench note); BODY mode against a real hidden tag not verified |
| [BURST SCOPE](app-sdk/apps/burst/app.json) | SDK apps | Bench-verified | host | host: [test_burst_app](bench/tests/test_burst_app.c), [test_burst_synth](bench/tests/test_burst_synth.c) and 4 more |
| [CARRIER game](app-sdk/apps/carrier/main.c) | SDK apps | Hardware-verified | TDP4 LR2021 | host: [test_carrier_app](bench/tests/test_carrier_app.c), [test_lap3d](bench/tests/test_lap3d.c), [test_lap3d_exports](bench/tests/test_lap3d_exports.py); 10 min soak on the board, no resets, flight engine 9 to 13 ms (bench note) |
| [CUSTOM DECODER example](app-sdk/apps/custom_decoder/app.json) | SDK apps | Bench-verified | host | host: [test_services26.py](app-sdk/tests/test_services26.py) |
| [DECODER VIEWER example](app-sdk/apps/decoder-viewer/app.json) | SDK apps | Implemented | host | none |
| [DESKTOP EXPORT example](app-sdk/apps/desktop_export/app.json) | SDK apps | Bench-verified | host | host: [test_tx_desktop26.py](app-sdk/tests/test_tx_desktop26.py) |
| [DICE](app-sdk/apps/dice/app.json) | SDK apps | Bench-verified | host | host: [test_tap_dice_qol_ui](bench/tests/test_tap_dice_qol_ui.py) |
| [DISSECT](app-sdk/apps/dissect/app.json) | SDK apps | RF-verified | TDP4 LR2021, TDP4 SX1262, NANO | host: [test_dissect_sim.py](app-sdk/tests/test_dissect_sim.py), [test_lap_sig](bench/tests/test_lap_sig.c); on the SX1262, 1.2.1 read a CC1101 at 2,400 baud in all 17 captures of 50 s, with 1.2.2 and the firmware beside it all 15 captures of 45 s also showed in the live spectrum (7 of 15 before) and an on/off test code from a HackRF 3 of 3 times (bench note); decoded an ASK signal at 1084 Bd from a bench transmitter and replayed it (bench note); OOK and ASK on one capture set were unreadable; trigger +3 to +6 decoded 9 of 10, +7 0 of 10. On TDP4 with an RTL-SDR, FOX HUNT opened DISSECT at 433.920 MHz. The board measured a 288-bit test burst as FSK at 1,202 baud. FILES opened the saved capture, and Desktop in the simulator read the same modulation, rate and bit count. |
| [GAMEPAD TESTER](app-sdk/apps/gamepad_tester/main.c) | SDK apps | Bench-verified | host | host: [test_lap_sensor_examples](bench/tests/test_lap_sensor_examples.py) |
| [GATT SENSOR](app-sdk/apps/gatt_sensor/app.json) | SDK apps | Bench-verified | host | host: [test_ble_peripheral.py](app-sdk/tests/test_ble_peripheral.py) |
| [GPS SKY](app-sdk/apps/gps_sky/main.c) | SDK apps | Bench-verified | host | host: [test_lap_sensor_examples](bench/tests/test_lap_sensor_examples.py) |
| [HACKRF SIGNAL example](app-sdk/apps/hackrf_signal/app.json) | SDK apps | Bench-verified | host | host: [test_tx_desktop26.py](app-sdk/tests/test_tx_desktop26.py) |
| [IRIDIUM BURSTS](app-sdk/apps/iridium/app.json) | SDK apps | Bench-verified | host | host: [test_iridium_app](bench/tests/test_iridium_app.c), [test_iridium_pinball_qol_ui](bench/tests/test_iridium_pinball_qol_ui.py); 0 bursts heard indoors |
| [LAN SCAN](app-sdk/apps/lan_scan/README.md) | SDK apps | Bench-verified | host | host: [test_net_apps_qol_ui](bench/tests/test_net_apps_qol_ui.py), [test_netdiag28.py](app-sdk/tests/test_netdiag28.py) |
| [CARRIER LEVEL](app-sdk/apps/level/app.json) | SDK apps | Hardware-verified | TDP4 LR2021 | host: [test_trial_apps_qol_ui](bench/tests/test_trial_apps_qol_ui.py); LEVEL 1.1 opens on 2.23.2 (bench note) |
| [LORA HUNT demo](app-sdk/apps/lora_hunt_demo/app.json) | SDK apps | Implemented | host | none |
| [MESHLANG translator languages](app-sdk/apps/meshlang/README.md) | SDK apps | Hardware-verified | TDP4 LR2021 | host: [test_pad_mesh_apps_qol_ui](bench/tests/test_pad_mesh_apps_qol_ui.py), [test_mt_xlate_lang](bench/tests/test_mt_xlate_lang.c); Italian pack downloaded on the board, 169 KB, hash checked (bench note) |
| [MESHLING](app-sdk/apps/meshling/app.json) | SDK apps | Hardware-verified | TDP4 LR2021 | host: [test_pad_mesh_apps_qol_ui](bench/tests/test_pad_mesh_apps_qol_ui.py); opens on 2.23.2 (bench note) |
| [MESHTASTIC node](app-sdk/apps/meshtastic/README.md) | SDK apps | RF-verified | TDP4 LR2021, TDP4 SX1262 | host: [test_mt_proto](bench/tests/test_mt_proto.c), [test_mt_scan](bench/tests/test_mt_scan.c) and 3 more; against a real Meshtastic 2.7.26 node: node info, text, encrypted DMs with acks, traceroute and telemetry both ways (bench note); admin messages and MQTT not included |
| [MIX SCOPE](app-sdk/apps/mix_scope/app.json) | SDK apps | Bench-verified | host | host: [test_mix_scope_sim.py](app-sdk/tests/test_mix_scope_sim.py), [test_mix_new.py](app-sdk/tests/test_mix_new.py), [test_lap_mixrf](bench/tests/test_lap_mixrf.c); not yet run on a keyboard |
| [MORSE](app-sdk/apps/morse/app.json) | SDK apps | Bench-verified | host | host: [test_cw.py](app-sdk/tests/test_cw.py), [test_morse_app](bench/tests/test_morse_app.c), [test_sim.py](app-sdk/apps/morse/tests/test_sim.py); made-up signals only, not yet run on a board |
| [NET DIAG](app-sdk/apps/net_diag/README.md) | SDK apps | Bench-verified | host | host: [test_net_apps_qol_ui](bench/tests/test_net_apps_qol_ui.py), [test_netdiag28.py](app-sdk/tests/test_netdiag28.py) |
| [NFC TAGS example](app-sdk/apps/nfc_tags/app.json) | SDK apps | Bench-verified | host | host: [test_radio_io_sim.py](app-sdk/tests/test_radio_io_sim.py) |
| [PACKET IO example](app-sdk/apps/packet_io/app.json) | SDK apps | Bench-verified | host | host: [test_radio_io_sim.py](app-sdk/tests/test_radio_io_sim.py) |
| [PAGERS scan and decode](app-sdk/apps/pagers/README.md) | SDK apps | Bench-verified | host | host: [test_pagers.py](app-sdk/apps/pagers/tests/test_pagers.py); IQ fixtures are generated, not recorded; no real page decoded by this app |
| [PINBALL](app-sdk/apps/pinball/README.md) | SDK apps | Hardware-verified | TDP4 LR2021 | host: [test_pinball](bench/tests/test_pinball.c); opens on 2.23.2 (bench note) |
| [REMINDER example](app-sdk/apps/reminder/main.c) | SDK apps | Bench-verified | host | host: [test_system25.py](app-sdk/tests/test_system25.py) |
| [RFLAB bench instrument](app-sdk/apps/rflab/app.json) | SDK apps | Hardware-verified | TDP4 LR2021 | host: [test_rflab](bench/tests/test_rflab.c), [test_rflab_cmp](bench/tests/test_rflab_cmp.c); opens on 2.23.2 (bench note) |
| [SCANNER DB example](app-sdk/apps/scanner_db/app.json) | SDK apps | Bench-verified | host | host: [test_radio_io_sim.py](app-sdk/tests/test_radio_io_sim.py) |
| [SCOPED FILES example](app-sdk/apps/scoped_files/main.c) | SDK apps | Bench-verified | host | host: [test_system25.py](app-sdk/tests/test_system25.py) |
| [SENTRY service](app-sdk/apps/sentry/app.json) | SDK apps | Bench-verified | host | host: [test_lap_kit](bench/tests/test_lap_kit.c) |
| [SERVICE LOGGER and NOTIFIER](app-sdk/apps/service_logger/app.json) | SDK apps | Bench-verified | host | host: [test_services26.py](app-sdk/tests/test_services26.py) |
| [SOUND BOARD](app-sdk/apps/sound_board/app.json) | SDK apps | Bench-verified | host | host: [test_net_audio.py](app-sdk/tests/test_net_audio.py) |
| [SPECTRE spectrum analyser](app-sdk/apps/spectre/app.json) | SDK apps | Bench-verified | host | host: [test_lap_radio](bench/tests/test_lap_radio.c) |
| [TAP packet analyser](app-sdk/apps/tap/README.md) | SDK apps | Bench-verified | host | host: [test_capture27.py](app-sdk/tests/test_capture27.py), [test_wifi_apps.py](app-sdk/tests/test_wifi_apps.py) |
| [LakeShark Node (T-Beam 1W2 over BLE)](app-sdk/apps/tbeam_node/app.json) | SDK apps | RF-verified | TDP4 LR2021, T-Beam 1W2 | host: [run_tests.py](app-sdk/apps/tbeam_node/test/run_tests.py); census of real senders over the BLE link: 4190 bursts in 30 s at 2.426 GHz, and two 433.9 MHz senders at 131 ms (about 4900 Bd) found, as OOK (bench note); sub-GHz sender grouping and Z-Wave scan not verified |
| [TCP PROBE example](app-sdk/apps/tcp_probe/app.json) | SDK apps | Bench-verified | host | host: [test_net_audio.py](app-sdk/tests/test_net_audio.py) |
| [THROUGHPUT iperf client](app-sdk/apps/throughput/README.md) | SDK apps | Bench-verified | host | host: [test_netdiag28.py](app-sdk/tests/test_netdiag28.py) |
| [TOPIC READER and WRITER examples](app-sdk/apps/topic_reader/main.c) | SDK apps | Bench-verified | host | host: [test_system25.py](app-sdk/tests/test_system25.py) |
| [TRACK VIEWER](app-sdk/apps/track_viewer/main.c) | SDK apps | Bench-verified | host | host: [test_lap_sensor_examples](bench/tests/test_lap_sensor_examples.py) |
| [WIFI ENERGY (LR2021)](app-sdk/apps/wifi_energy/README.md) | SDK apps | Bench-verified | host | host: [test_wifi_apps.py](app-sdk/tests/test_wifi_apps.py) |
| [WIFI SURVEY](app-sdk/apps/wifi_survey/README.md) | SDK apps | Bench-verified | host | host: [test_wifi_survey_rec](bench/tests/test_wifi_survey_rec.c), [test_wifi_apps.py](app-sdk/tests/test_wifi_apps.py) |
| [WIFI WATCH](app-sdk/apps/wifi_watch/README.md) | SDK apps | Bench-verified | host | host: [test_wifi_watch_core](bench/tests/test_wifi_watch_core.c), [test_wifi_apps.py](app-sdk/tests/test_wifi_apps.py) |
| NXDN decode | Planned | Planned |  | frequency lists carry NXDN channels; there is no decoder |
| VDL2 decode | Planned | Planned |  | frequency lists carry VDL2 channels; there is no decoder |

## RF evidence pass

One board. T-Display P4 with the LR2021, console over USB serial,
build `3.4.0-g62f2e16b49b2-dirty` (a local build of 3.4.0, not a tagged
release), external antenna on the MMCX port, audio muted, no RTL-SDR or HackRF
attached. With no second receiver there was no way to tell what was on air, so
a zero below means nothing was decoded, not that nothing was sent. Frequency
and gain were restored to the values found.

| Feature | Run | Result |
|---|---|---|
| AIS | not run | The LR2021 receiver does not offer AIS and the app reports no receiver without an RTL-SDR or HackRF. Unverified. |
| FLEX | LR2021 I/Q path, 152.600 MHz 3.0 min and 929.6125 MHz 2.7 min | FLEX page open and listening; 0 pages, 0 RICs, 0 errors. Nothing on air, unverified. |
| FT8 | LR2021 cannot tune HF; built-in test source, 3 slots | 5 decodes, for example `K1ABC W9XYZ EN37`. One decode took 14.0 s of a 15 s slot and the IDLE1 task watchdog warned; no reset. No band signal received, unverified. |
| ACARS | LR2021 I/Q path, 131.550 MHz about 14 min, 130.025 MHz 4 min, 129.125 MHz 4 min | 0 messages, 0 bad CRCs. The sync counter rose to 152, the noise rate. Nothing on air, unverified. |
| SSTV | LR2021 NFM with the SSTV decoder on, 144.500 MHz and 145.800 MHz 2 min each | 0 syncs, 0 pictures; carrier level 0.4 to 0.8 percent. Nothing on air, unverified. |

## HackRF-sourced pass

Same board and build as above. A HackRF One sent I/Q
files built from the repo's own host-test generators (FLEX, ACARS and SSTV
audio, FM or AM modulated on the PC). Amp off, TX VGA 0 unless stated, about
1 m from the board, 2 Msps, signal at 433.500 MHz, so nothing went out on an
aviation, marine or other safety channel. The board was tuned to 433.500 MHz
in each app and muted. Frequency, gain and mute were put back as found and
the stored settings read back with the same content.

| Feature | Sent | Decoded | CRC | Notes |
|---|---|---|---|---|
| AIS | nothing | not run | n/a | The LR2021 receiver offers no AIS and the HackRF was the transmitter, so there was no receiver. Nothing was sent on 161.975 or 162.025 MHz. |
| FLEX | 1600 bps 2-FSK, 4.8 kHz deviation, 6 pages a pass | 18 of 18 in the 3 passes that could be counted (VGA 0, VGA 8, VGA 0 with new RICs) | 0 codeword errors | 12 more passes at VGA 0 to 24 went out after the 16-entry page log was full, so they were not counted. Page text read back as sent (the list cuts it to 18 characters). |
| ACARS | 2400 baud MSK on AM, 80 percent depth, 5 messages a pass, VGA 0, 0 and 8 | 15 of 15 | 0 bad CRCs | Text read back as `.N123AB H1 LAKESHARK BENCH n`. The app stayed on the tuned 433.500 MHz, so no aviation channel was used. |
| SSTV | Robot 36, FM 3 kHz deviation, about 40 s, 2 passes at VGA 0 | 0 of 2 pictures | n/a | The VIS header was read as ROBOT 36 both times. Pass 1 gave 79 of 240 rows with 63 of 79 line syncs and a slant estimate of -6817 ppm; pass 2 gave 39 rows. The rows had the wrong colours, not the 8 bar card. The audio drop counter went from 16 to 280 over the two passes. Open. |
| FT8 | not run | n/a | n/a | The LR2021 cannot tune HF. |

A decode of a bench-generated signal from a HackRF is Hardware-verified in the
table above. It becomes RF-verified only when the same decode is seen from a
real transmitter.

## Open items

Release blockers that stay open in `bench/regressions.json` and limit the rows
above: recording watchdog, GPS track recording on a drive, CC1101 OOK replay,
LoRa waterfall selection reset, aircraft mini map watchdog, USB boot
enumeration, COM scanner reset, Flipper mute crash and universal radio tools.

## Keeping this table honest

- A level goes up only with a link to the evidence in the same row.
- A host test passing is Bench-verified, never more.
- A bench-generated signal sent by a HackRF and decoded on the board is Hardware-verified, not RF-verified.
- When a build regresses a row, lower it and say why.
