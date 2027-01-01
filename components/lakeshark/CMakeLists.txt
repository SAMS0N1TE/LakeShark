
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB_RECURSE LS_SRCS
        board/*.c core/*.c radio/*.c audio/*.c audio/words/*.c audio/*.cpp output/*.c dsp/*.c nfc/*.c rx/*.c
        apps/*/*.c apps/*/*.cpp apps/*/*.S)
else()
    file(GLOB_RECURSE LS_SRCS CONFIGURE_DEPENDS
        board/*.c core/*.c radio/*.c audio/*.c audio/words/*.c audio/*.cpp output/*.c dsp/*.c nfc/*.c rx/*.c
        apps/*/*.c apps/*/*.cpp apps/*/*.S)
endif()

# P25 uses IQ only. Retain OS4 research sources for explicit host benches;
# their learned classifiers and assembly model do not belong in firmware.
list(FILTER LS_SRCS EXCLUDE REGEX "/apps/p25/p25_os4_(decode|lut|nn|nn_model|nn_pie)\\.(c|S)$")

# The receiver and SDK apps read and write the same air log format.
list(APPEND LS_SRCS ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_air_log.c)

# LakeShark LR: no USB host, dongle drivers, SX1262 or dongle-only apps.
# lr_only_stubs.c answers for them with "not present".
if(CONFIG_LS_LR2021_ONLY)
    list(FILTER LS_SRCS EXCLUDE REGEX "/radio/(librtlsdr|rtlsdr_dev|tuner_[a-z0-9]+|hackrf_dev|hackrf_radio|esp_libusb|usb_host|usb_chan_guard|usb_boot_retry|usb_port_cycle)\.c$")
    list(FILTER LS_SRCS EXCLUDE REGEX "/board/ls_lora_sx126x\.c$")
    list(FILTER LS_SRCS EXCLUDE REGEX "/apps/cell/")
    list(FILTER LS_SRCS EXCLUDE REGEX "/apps/rec/rec_catch[a-z_]*\.c$")
else()
    list(FILTER LS_SRCS EXCLUDE REGEX "/lr_only_stubs\.c$")
    # Visit by visit what was heard at a place: CELL's book uses the SDK's own.
    list(APPEND LS_SRCS ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_visits.c)
endif()

# Radio B (second LR2021 on SPI3, radio/lrb) and the vendored MIT lr2021_iq
# library it runs on: only in builds with CONFIG_LS_LRB.
set(LS_LRB_INCLUDES "")
if(CONFIG_LS_LRB)
    list(APPEND LS_LRB_INCLUDES radio/lr2021_iq radio/lrb)
else()
    list(FILTER LS_SRCS EXCLUDE REGEX "/radio/(lr2021_iq|lrb)/")
endif()

# Apps kept in the internal app storage as firmware modules (apps/tui/ls_mod.h).
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ls_modules.cmake)
ls_modules_filter(LS_SRCS "components/lakeshark/")

file(GLOB LS_APP_DIR_CANDIDATES ${CMAKE_CURRENT_SOURCE_DIR}/apps/*)
set(LS_APP_INCLUDES "")
foreach(d ${LS_APP_DIR_CANDIDATES})
    if(IS_DIRECTORY ${d})
        list(APPEND LS_APP_INCLUDES ${d})
    endif()
endforeach()
list(APPEND LS_SRCS lakeshark_backend.c radio/iq_app_control.c)
list(REMOVE_DUPLICATES LS_SRCS)

idf_component_register(
    SRCS ${LS_SRCS}
    INCLUDE_DIRS
        .
        board
        core
        radio
        audio
        output
        dsp
        rx
        ${LS_APP_INCLUDES}
        ${LS_LRB_INCLUDES}
        nfc
    REQUIRES
        ls_textpack
        mbedtls
        esp_driver_ppa
        esp_driver_jpeg
        usb
        driver
        esp_driver_uart
        esp_timer
        esp_netif
        lwip
        esp_hw_support
        esp_mm
        hal
        bootloader_support
        spi_flash
        nvs_flash
        console
        espcoredump
        esp_app_format
        fatfs
        spiffs
        mbelib
        p25_phase2
        imbe_vocoder
        esp32_p4_wifi6_touch_lcd_4b
        bsp_extra
        esp_codec_dev
        esp_lcd
        klatt_tts
)

if(NOT CMAKE_SCRIPT_MODE_FILE)
    include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ls_sigid_pack.cmake)
    ls_sigid_pack(${COMPONENT_LIB})
endif()

# esp_err_to_name() answers "UNKNOWN ERROR" for every code, ESP_OK included,
# when IDF's name table is compiled out (as this board's image does for app
# space). Route every caller to a small table instead (core/ls_err_name.c).
if(NOT CONFIG_ESP_ERR_TO_NAME_LOOKUP)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_err_to_name" "-Wl,-u,__wrap_esp_err_to_name")
endif()

# IDF's USB host driver calls this one (the top CMakeLists.txt, radio/usb_chan_guard.h).
if(NOT CONFIG_LS_LR2021_ONLY)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,ls_usb_chan_decode_intr")
endif()

# IDF's two calls that list the heap keep interrupts off for all of it. Every caller,
# IDF's own among them, gets the one that does it in slices (core/ls_heap.c).
idf_component_get_property(ls_heap_dir heap COMPONENT_DIR)
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/core/ls_heap.c PROPERTIES
    COMPILE_OPTIONS "-I${ls_heap_dir};-I${ls_heap_dir}/private_include;-I${ls_heap_dir}/tlsf/include")
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=heap_caps_get_info" "-Wl,-u,__wrap_heap_caps_get_info"
    "-Wl,--wrap=heap_caps_get_largest_free_block" "-Wl,-u,__wrap_heap_caps_get_largest_free_block")

# Keys, TLS, passwords and apps all take their random numbers through core/ls_random.c,
# which mixes in noise read at boot.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=esp_random" "-Wl,-u,__wrap_esp_random"
    "-Wl,--wrap=esp_fill_random" "-Wl,-u,__wrap_esp_fill_random")

# LAKE TV's H.264 decoder, tinyh264 (Apache-2.0, tinyh264/LICENSE), and its
# Opus decoder for studio channel soundtracks, libopus (BSD-3-Clause,
# opus/LICENSE), both prebuilt. Only the T-Display-P4 family and the CoreP4X
# build the receiver (LS_HAS_LAKE_TV) and link them, and only where TV is
# not a module: on the T-Display-P4 the "tv" module carries them
# (components/apps/modules/modules.json, board/tv_h264.h, board/tv_opus.h).
if((CONFIG_LS_BOARD_T_DISPLAY_P4 OR CONFIG_LS_BOARD_M5_COREP4X) AND NOT (CONFIG_LS_BOARD_T_DISPLAY_P4 AND CONFIG_LS_APP_MODULES) AND NOT CMAKE_SCRIPT_MODE_FILE)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "${CMAKE_CURRENT_LIST_DIR}/tinyh264/libtinyh264.a"
                          "${CMAKE_CURRENT_LIST_DIR}/opus/libopus_dec.a")
endif()

# REC's ISM decoder (apps/rec/rec_ism.c) uses the 433 MHz decoder that lives in
# the apps component (tui/experiments/lr433_dec.c). On builds where nothing in
# the apps library refers to it first (the headless NANO and LCD configs), the
# linker would skip that object; ask for its symbols up front.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,lr433_decode" "-Wl,-u,lr433_proto_class")

set(P25_C_SOURCES
    apps/p25/scanner.c
    apps/p25/dsd_main.c
    apps/p25/p25_demod_mode.c
    apps/p25/dsd_symbol.c
    apps/p25/dsd_dibit.c
    apps/p25/dsd_frame_sync.c
    apps/p25/dsd_frame.c
    apps/p25/dsd_filters.c
    apps/p25/dsp_pipeline.c
    apps/p25/p25p1_heuristics.c
    apps/p25/p25p1_hdu.c
    apps/p25/p25p1_ldu.c
    apps/p25/p25p1_ldu1.c
    apps/p25/p25p1_ldu2.c
    apps/p25/p25p1_tdu.c
    apps/p25/p25p1_tdulc.c
    apps/p25/p25_lcw.c
    apps/p25/p25p1_check_nid.c
    apps/p25/diag.c
)
# Format checking back on for this component, against the project-wide
# -Wno-format in the root CMakeLists. That flag exists for ESP-IDF and the
# vendored trees, not for this code. The vendored P25 sources below keep their
# own -Wno-format: per-source options are applied after per-target ones, so
# they still win.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wformat -Wno-format-truncation)

set_source_files_properties(${P25_C_SOURCES}
    PROPERTIES COMPILE_FLAGS
    "-Wno-unused-function -Wno-unused-variable -Wno-incompatible-pointer-types -Wno-format -Wno-int-conversion -Wno-return-type -Wno-implicit-function-declaration"
)

set_source_files_properties(
    apps/p25/p25p1_check_hdu.cpp
    apps/p25/p25p1_check_ldu.cpp
    apps/p25/Hamming.cpp
    PROPERTIES COMPILE_FLAGS
    "-Wno-unused-function -Wno-unused-variable -Wno-register -fno-use-cxa-atexit -fno-exceptions"
)

# Size build: the radio core stays fast. DSP, decoders, audio and radio I/O
# keep -O2; settings, console and glue are compiled for size.
if(CONFIG_COMPILER_OPTIMIZATION_SIZE)
    file(GLOB_RECURSE LS_HOT_SRCS
        ${CMAKE_CURRENT_LIST_DIR}/dsp/*.c ${CMAKE_CURRENT_LIST_DIR}/audio/*.c
        ${CMAKE_CURRENT_LIST_DIR}/radio/*.c ${CMAKE_CURRENT_LIST_DIR}/apps/p25/*.c
        ${CMAKE_CURRENT_LIST_DIR}/apps/fm/*.c ${CMAKE_CURRENT_LIST_DIR}/apps/adsb/*.c
        ${CMAKE_CURRENT_LIST_DIR}/apps/dmr/*.c ${CMAKE_CURRENT_LIST_DIR}/apps/acars/*.c
        # The cell search's arithmetic (not its book, screens or files).
        ${CMAKE_CURRENT_LIST_DIR}/apps/cell/lte_*.c
        ${CMAKE_CURRENT_LIST_DIR}/board/ls_panel.c)
    # In those folders but never on a sample or buffer path: settings and
    # profile parsing, stores, SD programs, tuner register setup, health and
    # diagnostics reports. Measured -O2 -> -Os: about 27 KB.
    foreach(f radio/receiver_diagnostics.c radio/radio_health.c radio/iq_mission.c
              radio/rx_plan.c radio/librtlsdr.c radio/tuner_e4k.c radio/tuner_fc0012.c
              radio/tuner_fc0013.c radio/tuner_fc2580.c radio/tuner_r82xx.c
              apps/p25/p25_profile.c apps/p25/p25_program.c apps/p25/p25_program_sd.c
              apps/p25/p25_sites.c apps/p25/p25_geo.c apps/p25/p25_p2_bench.c
              apps/p25/p25_cqpsk_controls.c apps/fm/aprs_store.c apps/fm/ais_store.c
              apps/adsb/uat_weather.c audio/call_store.c
              # control traffic, not samples: the transmit-token broker, P25
              # trunking messages (tens a second), the scan controller and
              # the health snapshot published at UI rate. About 7 KB.
              radio/tx_broker.c apps/p25/p25_tsbk.c apps/p25/scan_ctrl.c
              apps/p25/p25_health.c
              # the LR2021 direct filter: its inner loop is the same 13
              # instructions at -Os and -O2, the rest designs the table
              # once. About 240 B.
              apps/p25/p25_lr_direct.c
              # settings, console commands, NVS and SD stores, retry and
              # policy bookkeeping, the ADS-B demo: run on a command, a key
              # or a timer, never on a sample or a buffer.
              radio/radio_frontend.c radio/tx_policy.c radio/radio_open_retry.c
              radio/usb_boot_retry.c radio/usb_port_cycle.c radio/iq_app_control.c
              radio/ls_radios.c
              apps/fm/same_store.c apps/fm/fm_bcast_cmd.c apps/fm/fm_mode_label.c
              apps/fm/fm_lifecycle.c apps/p25/p25_iq_capture_command.c
              apps/p25/scan_ctrl_nvs.c apps/p25/p25_entry_settings.c
              apps/p25/p25_tg_roster.c apps/p25/p25_pack.c apps/p25/p25_p2_follow.c
              apps/adsb/uat_console.c apps/adsb/adsb_demo.c apps/dmr/dmr_report.c
              apps/adsb/air_log.c apps/adsb/adsb_filter.c apps/adsb/air_tape.c apps/adsb/ls_air_id.c
              # control and bookkeeping around the receivers (archive, scan
              # and mode control, USB descriptors, tones, speech): -Os saves
              # about 6 KB and none of it touches a sample.
              audio/call_archive.c audio/notification_tone.c audio/audio_events.c audio/plane_audio.c audio/speech.c audio/speech_text.c audio/words/speech_words.c audio/words/speech_read.c audio/words/speech_guess.c audio/words/word_reader.c audio/call_recorder.c audio/mesh_phrase.c radio/usb_net_desc.c radio/usb_host.c radio/iq_coverage.c apps/fm/air_scan.c apps/fm/fm_air.c apps/fm/fm_wx.c apps/fm/fm_bcast.c apps/adsb/app_adsb.c apps/adsb/adsb_state.c apps/acars/acars_app.c apps/p25/scanner.c apps/p25/p25_qual.c apps/p25/p25_voice_hold.c
              dsp/sigid.c dsp/sigid_pack.c dsp/sigid_channel.c apps/fm/fm_hf.c audio/tone.c apps/p25/grant_follower.c)
        list(REMOVE_ITEM LS_HOT_SRCS ${CMAKE_CURRENT_LIST_DIR}/${f})
    endforeach()
    # radio/hackrf_radio.c stays here at -O2: besides the vendor-request
    # packing it holds the HackRF's decimator, which runs on every sample a
    # sub-2 MSPS app takes from it (4 MB/s in, AIS, POCSAG, P25).
    # -mno-save-restore: the component is built with -msave-restore (root
    # CMakeLists.txt); the hot files keep inline prologues.
    set_source_files_properties(${LS_HOT_SRCS} PROPERTIES COMPILE_OPTIONS "-O2;-mno-save-restore")
endif()
