cmake_minimum_required(VERSION 3.18)
project(lakeshark_bench C CXX)
find_package(Python3 QUIET COMPONENTS Interpreter)
include(${CMAKE_CURRENT_SOURCE_DIR}/skips.cmake)

add_executable(test_r82_gain tests/test_r82_gain.c ../components/lakeshark/radio/tuner_r82xx.c)
target_include_directories(test_r82_gain PRIVATE shims ../components/lakeshark/radio)
add_test(NAME test_r82_gain COMMAND test_r82_gain)

add_executable(test_character_mix_helpers tests/test_character_mix_helpers.c
    ../components/apps/tui/ls_tui_ui.c ../components/apps/tui/ls_glyph.c ../components/apps/tui/ls_icons.c
    ../components/apps/tui/tuilib/tui_core.c ../components/apps/tui/ls_i18n.c shims/ls_touch_none.c)
target_include_directories(test_character_mix_helpers PRIVATE
    shims ../components/apps/tui ../components/apps ../components/lakeshark)
target_compile_options(test_character_mix_helpers PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_character_mix_helpers PRIVATE -Wl,--gc-sections)
add_test(NAME test_character_mix_helpers COMMAND test_character_mix_helpers)

add_executable(test_ui_perf tests/test_ui_perf.c
    ../components/apps/tui/ls_ui_perf.c)
target_include_directories(test_ui_perf PRIVATE ../components/apps/tui)
add_test(NAME test_ui_perf COMMAND test_ui_perf)

add_executable(test_hamming_tables tests/test_hamming_tables.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../components/lakeshark/apps/p25/Hamming.cpp)
target_include_directories(test_hamming_tables PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../components/lakeshark/apps/p25)
add_test(NAME test_hamming_tables COMMAND test_hamming_tables)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
# gcc on Linux predefines `unix` to 1 in gnu modes, which turns the SDK's
# lap_time_t field `int64_t unix;` into a syntax error.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_options(-Uunix)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(FW  ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(APP ${FW}/components/lakeshark/apps)
set(SIGID_DSP ${FW}/components/lakeshark/dsp/sigid_channel.c
    ${FW}/components/lakeshark/dsp/sigid.c ${FW}/components/lakeshark/dsp/sigid_pack.c)
add_executable(test_sigid tests/test_sigid.c tests/sigid_lr_fixture.c ${FW}/main/ls_sigid_lr.c
    ${SIGID_DSP} ${FW}/main/ls_sigid_live.c ${FW}/components/lakeshark/dsp/spectrum.c)
target_include_directories(test_sigid PRIVATE shims ${FW}/components/lakeshark/core ${FW}/components/lakeshark/dsp
    ${FW}/components/lakeshark/board ${FW}/components/lakeshark/radio ${FW}/components/meshcore)
target_compile_definitions(test_sigid PRIVATE SIGID_CARD="${FW}/data/sigid/sigs.txt"
    SIGID_ADVERT="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sigid_meshcore_advert_910525_sf7_bw62k5.iq16"
    SIGID_PULSES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sigid_lr_pulses_910525.iq16")
if(MINGW)
    target_compile_options(test_sigid PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/p25pack/shims/posix.h)
endif()
target_link_libraries(test_sigid PRIVATE m)
include(${FW}/cmake/ls_sigid_pack.cmake)
ls_sigid_pack(test_sigid)
add_test(NAME test_sigid COMMAND test_sigid)
add_executable(test_sigid_eval tests/test_sigid_eval.c ${FW}/components/lakeshark/dsp/sigid.c
    ${FW}/components/lakeshark/dsp/sigid_pack.c ${FW}/components/lakeshark/dsp/spectrum.c)
target_include_directories(test_sigid_eval PRIVATE shims ${FW}/components/lakeshark/core ${FW}/components/lakeshark/dsp)
target_link_libraries(test_sigid_eval PRIVATE m)
ls_sigid_pack(test_sigid_eval)
add_test(NAME test_sigid_eval COMMAND test_sigid_eval ${FW}/data/sigid/sigid_pack.txt 90)
# LS_TEXT/LS_TXT (components/ls_textpack): on the host they are the literal itself.
include_directories(${FW}/components/ls_textpack/include)

set(P2 ${FW}/components/p25_phase2)
file(GLOB P2_SOURCES ${P2}/upstream/*.c ${P2}/upstream/*.cc)
add_library(p25_phase2_host STATIC ${P2}/p25_phase2.cpp ${P2_SOURCES})
target_include_directories(p25_phase2_host PUBLIC ${P2} PRIVATE ${P2}/upstream)
target_compile_options(p25_phase2_host PRIVATE -O2 $<$<COMPILE_LANGUAGE:C>:-fsingle-precision-constant>)
add_executable(p25p2_replay tools/p25p2_replay.cpp)
target_link_libraries(p25p2_replay p25_phase2_host m)

set(CARTO ${FW}/components/libcarto/upstream)
set(PMT   ${FW}/components/pmtiles)

set(DMR_CORE_SRCS
    ${APP}/dmr/dmr_sync.c ${APP}/dmr/dmr_slot.c ${APP}/dmr/dmr_bptc.c
    ${APP}/dmr/dmr_lc.c ${APP}/dmr/dmr_burst.c ${APP}/dmr/dmr_framer.c
    ${APP}/dmr/dmr_csbk.c ${APP}/dmr/dmr_emb.c ${APP}/dmr/dmr_symsync.c)
set(DMR_WATCH_SRCS
    ${DMR_CORE_SRCS}
    ${APP}/dmr/dmr_watch.c ${APP}/dmr/dmr_report.c ${APP}/dmr/dmr_listen.c
    ${FW}/bench/shims/dmr_voice_none.c)
# The same, with the real AMBE+2 vocoder behind it.
set(DMR_WATCH_VOICE_SRCS
    ${DMR_CORE_SRCS}
    ${APP}/dmr/dmr_watch.c ${APP}/dmr/dmr_report.c ${APP}/dmr/dmr_listen.c
    ${APP}/dmr/dmr_voice.c ${FW}/components/lakeshark/audio/ambe_vcw.c)
set(NXDN_VIEW_SRCS
    ${APP}/nxdn/nxdn_fec.c ${APP}/nxdn/nxdn_l3.c ${APP}/nxdn/nxdn_rx.c
    ${APP}/nxdn/nxdn_watch.c ${APP}/nxdn/nxdn_symsync.c ${APP}/nxdn/nxdn_app.c
    ${FW}/components/apps/tui/ls_nxdn_view.c ${FW}/bench/shims/nxdn_voice_none.c)
# LOCKER's card on the host is ./locker_card (tests/test_locker_qol_ui.py fills it).
set_source_files_properties(${FW}/components/apps/tui/screens/ext/scr_locker.c
    PROPERTIES COMPILE_DEFINITIONS LOCKER_CARD="locker_card")
# These name core/ls_mem_plain.h from components/lakeshark, which few tests have in their path.
set_source_files_properties(
    ${FW}/components/lakeshark/apps/p25/dsd_main.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_panel.c
    ${FW}/components/lakeshark/output/event_stream.c
    ${FW}/components/lakeshark/radio/librtlsdr.c
    ${FW}/main/ls_chat.c ${FW}/main/ls_p25_packs.c ${FW}/main/ls_packs.c
    ${FW}/main/ls_sigid_ctx.c ${FW}/main/ls_wifi.c
    PROPERTIES INCLUDE_DIRECTORIES ${FW}/components/lakeshark)
# SUB-GHZ frame sizes, for tests/test_subghz_stack.py.
set_source_files_properties(${FW}/components/apps/tui/screens/ext/scr_subghz.c
    PROPERTIES COMPILE_OPTIONS -fstack-usage)
set(LS_TUI_APP_SRCS
    # The shared bearing map (DRONES FIND, FOX HUNT) and the braille ink it draws with.
    ${FW}/components/apps/tui/ls_bearing.c
    ${FW}/components/apps/tui/ls_bearing_view.c
    ${FW}/components/apps/tui/ls_aim.c
    ${FW}/components/apps/tui/ls_df.c
    ${FW}/components/apps/tui/ls_df_fit.c
    ${FW}/components/apps/tui/ls_map_ink.c
    ${FW}/components/apps/tui/screens/ext/scr_report.c
    ${FW}/components/apps/tui/screens/ext/scr_locker.c
    ${FW}/components/apps/tui/screens/ext/scr_chat.c
    ${FW}/components/apps/tui/ls_chat_tile.c
    ${FW}/bench/shims/ls_hub_host.c
    ${FW}/components/apps/tui/ls_lock.c
    ${FW}/components/lakeshark/core/ls_tz.c
    ${FW}/components/apps/tui/ls_sweep.c
    ${FW}/components/apps/tui/ls_sigs.c
    ${FW}/components/apps/tui/ls_tail.c
    ${FW}/components/apps/tui/ls_sweep_ui.c
    ${FW}/components/apps/tui/ls_ble_names.c
    ${FW}/app-sdk/lib/lap_ids_fmt.c
    ${FW}/components/apps/tui/ls_deskframe.c   # the radio apps' desk menu bar and toolbar
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/apps/tui/ls_rid.c
    ${FW}/components/apps/tui/ls_rid_ui.c
    ${FW}/components/apps/tui/ls_rid_wifi.c
    ${FW}/components/apps/tui/ls_rid_gear.c
    ${FW}/components/apps/tui/ls_drone_wide.c
    ${FW}/components/apps/tui/ls_drone_video.c
    ${FW}/app-sdk/lib/lap_ofdm.c
    ${FW}/app-sdk/lib/lap_wide.c ${FW}/app-sdk/lib/lap_wide_sweep.c
    ${FW}/app-sdk/lib/lap_rid.c
    ${FW}/app-sdk/lib/lap_sky.c
    ${FW}/app-sdk/lib/lap_room.c
    ${FW}/components/apps/tui/ls_drone_ui.c
    ${FW}/bench/shims/ls_drone_watch_fake.c
    ${FW}/bench/shims/ls_music_view_fake.c
    ${DMR_WATCH_SRCS}
    ${APP}/dmr/dmr_app.c          # the DMR view's voice switch, slot choice and archive feed
    ${NXDN_VIEW_SRCS}
    ${FW}/components/apps/tui/experiments/rs41_store.c
    ${FW}/components/apps/tui/ls_audio_view.c
    ${FW}/components/apps/tui/ls_audio_layers.c
    ${FW}/components/apps/tui/ls_music_options.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/ls_calls.c
    ${FW}/components/lakeshark/audio/call_archive.c
    ${FW}/components/lakeshark/audio/call_recorder.c
    ${FW}/components/lakeshark/audio/call_store.c
    ${FW}/components/apps/tui/ls_compass_art.c
    ${FW}/bench/tools/lssim_p25_settings.c
    ${FW}/components/apps/tui/ls_radio_panel.c
    ${FW}/components/apps/tui/ls_level.c
    ${FW}/components/apps/tui/ls_scan_options.c
    ${FW}/components/apps/tui/ls_scan_view.c
    ${FW}/bench/tools/lssim_scan.c
    ${FW}/bench/tools/lssim_watch.c
    ${FW}/bench/shims/ls_mixrf_sim.c
    ${FW}/components/lakeshark/apps/rec/rec_scope.c
    ${APP}/subghz/subghz_file.c
    ${APP}/subghz/subghz_remote.c
    ${APP}/rec/rec_ook24.c
    ${FW}/components/apps/tui/ls_compass.c
    ${FW}/components/apps/tui/ls_app.c
    ${FW}/components/apps/tui/ls_app_docs.c
    ${FW}/components/apps/tui/ls_anim.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_update_view.c
    ${FW}/components/apps/tui/ls_here.c
    ${FW}/bench/tools/lssim_packs.c
    ${FW}/components/lakeshark/core/ls_uls.c
    ${FW}/components/apps/tui/ls_c6_view.c
    ${FW}/components/apps/tui/ls_skyplot.c
    ${FW}/components/apps/tui/ls_skyview.c
    ${FW}/components/apps/tui/ls_text.c
    ${FW}/components/apps/tui/ls_waterfall.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_quick.c
    ${FW}/components/apps/tui/ls_numpad.c
    ${FW}/components/apps/tui/ls_keyboard.c
    ${FW}/components/apps/tui/ls_glyph.c
    ${FW}/components/apps/tui/ls_route_live.c
    ${FW}/components/lakeshark/core/ls_route.c
    ${FW}/components/apps/tui/ls_notify.c
    ${FW}/components/apps/tui/ls_geo.c
    ${FW}/components/apps/tui/ls_picker.c
    ${FW}/components/apps/tui/ls_radio_select.c
    ${FW}/bench/tools/lssim_rsel.c
    ${FW}/components/apps/tui/ls_options.c
    ${FW}/components/apps/tui/ls_action.c
    ${FW}/components/apps/tui/ls_value.c
    ${FW}/components/apps/tui/ls_font_list.c
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_14.c
    ${FW}/components/lakeshark/core/ls_errlog.c
    ${FW}/bench/shims/ls_errlog_fake.c
    ${FW}/components/apps/tui/ls_term_scroll.c
    ${FW}/bench/shims/ls_term_fake.c
    ${FW}/bench/shims/tui_hw_stubs.c)

# The pages, which need the character grid; LS_EXP_SRCS does not.
set(LS_EXP_PAGE_SRCS
    ${FW}/components/apps/tui/experiments/page_radar.c
    ${FW}/components/apps/tui/experiments/page_air.c
    ${FW}/components/apps/tui/experiments/page_net.c
    ${FW}/components/apps/tui/experiments/page_collars.c
    ${FW}/components/apps/tui/experiments/page_p25site.c
    ${FW}/components/apps/tui/experiments/page_survey.c
    ${FW}/components/apps/tui/experiments/page_lr433.c
    ${FW}/components/apps/tui/experiments/page_pagers.c
    ${FW}/components/apps/tui/experiments/exp_ui.c
    ${FW}/components/apps/tui/experiments/sonde_math.c
    ${FW}/components/apps/tui/experiments/page_sonde.c)

set(LS_EXP_SRCS
    ${FW}/bench/shims/rs41_stream_fake.c
    ${FW}/components/apps/tui/experiments/exp_loramon.c
    ${FW}/components/apps/tui/experiments/exp_zwave.c
    ${FW}/components/apps/tui/experiments/exp_wisun.c
    ${FW}/components/apps/tui/experiments/lorafam_decode.c
    ${FW}/bench/shims/lorafam_fake.c
    ${FW}/components/apps/tui/ls_experiments.c
    ${FW}/components/apps/tui/ls_experiments_builtin.c
    ${FW}/components/apps/tui/experiments/exp_aviation.c
    ${FW}/components/apps/tui/experiments/aviation_decode.c
    ${APP}/adsb/uat_weather.c
    ${FW}/components/apps/tui/experiments/exp_uat.c
    ${APP}/adsb/uat_decode.c
    ${FW}/components/lakeshark/dsp/fsk_bits.c
    ${FW}/components/apps/tui/experiments/exp_rs41.c
    ${FW}/components/apps/tui/experiments/rs41_decode.c
    ${FW}/components/apps/tui/experiments/rs41_stream.c
    ${FW}/components/apps/tui/experiments/rs41_store.c
    ${FW}/components/apps/tui/experiments/exp_dfm17.c
    ${FW}/components/apps/tui/experiments/exp_atemos.c
    ${FW}/components/apps/tui/experiments/atemos_decode.c
    ${FW}/components/apps/tui/experiments/dfm_decode.c
    ${FW}/components/apps/tui/experiments/exp_p25site.c
    ${FW}/components/apps/tui/experiments/p25_sitefind.c
    ${FW}/components/apps/tui/experiments/exp_pagers.c
    ${FW}/components/apps/tui/experiments/pager_recon.c
    ${FW}/components/apps/tui/experiments/pager_iq.c
    ${FW}/components/apps/tui/experiments/pager_iq_radio.c
    ${APP}/fm/pocsag.c
    ${FW}/components/lakeshark/rx/ls_rx_head.c
    ${FW}/components/lakeshark/rx/rx_pocsag.c
    ${FW}/components/apps/tui/experiments/exp_rf.c
    ${FW}/components/apps/tui/experiments/exp_survey.c
    ${FW}/components/apps/tui/experiments/exp_lr433.c
    ${FW}/components/apps/tui/experiments/exp_radar.c
    ${FW}/components/apps/tui/experiments/radar_dsp.c
    ${FW}/components/apps/tui/experiments/lr433_dec.c
    ${APP}/rec/rec_ism.c
    ${APP}/rec/rec_fsk.c
    ${FW}/components/apps/tui/experiments/sensor_history.c
    ${FW}/components/apps/tui/experiments/lr433_history.c)

set(LS_TUI_APP_INCLUDES
    ${FW}/components/lakeshark/rx
    ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark/radio
    ${FW}/components/lakeshark/nfc
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark/board
    ${FW}/components/meshcore
    ${FW}/bench/shims)

add_compile_options(-Wall -Wextra -Wno-unused-parameter -g -O1)

if(LS_SANITIZE)
    include(CheckLinkerFlag)
    set(_san_compile "")
    set(_san_link    "")
    set(_san_active  "")

    check_linker_flag(C "-fsanitize=address" LS_HAS_ASAN_RT)
    if(LS_HAS_ASAN_RT)
        list(APPEND _san_compile "-fsanitize=address")
        list(APPEND _san_link    "-fsanitize=address")
        list(APPEND _san_active  "address")
    endif()

    check_linker_flag(C "-fsanitize=undefined" LS_HAS_UBSAN_RT)
    if(LS_HAS_UBSAN_RT)
        list(APPEND _san_compile "-fsanitize=undefined")
        list(APPEND _san_link    "-fsanitize=undefined")
        list(APPEND _san_active  "undefined")
    else()
        check_linker_flag(C "-fsanitize=undefined;-fsanitize-trap=undefined"
                          LS_HAS_UBSAN_TRAP)
        if(LS_HAS_UBSAN_TRAP)
            list(APPEND _san_compile
                "-fsanitize=undefined" "-fsanitize-trap=undefined")
            list(APPEND _san_link
                "-fsanitize=undefined" "-fsanitize-trap=undefined")
            list(APPEND _san_active "undefined(trap)")
        endif()
    endif()

    if(NOT _san_compile)
        message(FATAL_ERROR
            "LS_SANITIZE=ON but no working sanitizer flag found for this "
            "toolchain.  Install a gcc/clang that ships libasan+libubsan, "
            "or drop -Sanitize.")
    endif()

    add_compile_options(${_san_compile} -fno-omit-frame-pointer)
    add_link_options(${_san_link})

    string(REPLACE ";" "," _san_active_csv "${_san_active}")
    message(STATUS "LS_SANITIZE active: ${_san_active_csv}")
    if(NOT LS_HAS_ASAN_RT)
        message(WARNING
            "libasan not available on this host - sanitizer gate is "
            "running without AddressSanitizer.  This is expected on the "
            "stock MinGW/GCC 14.x distributions for Windows, which do "
            "not ship the sanitizer runtime archives.")
    endif()
endif()

include_directories(
    ${APP}/dmr
    ${APP}/nxdn
    ${FW}/components/lakeshark/audio
    ${CMAKE_CURRENT_SOURCE_DIR}/shims
    ${CMAKE_CURRENT_SOURCE_DIR}/harness
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures
    ${APP}/fm
    ${APP}/p25
    ${APP}/rec
    ${APP}/subghz
    ${APP}/adsb
    ${APP}/fm
    ${FW}/components/lakeshark/radio
    ${FW}/components/lakeshark/dsp
    ${FW}/components/lakeshark/board
    ${FW}/components/mbelib
    ${FW}/main
    ${FW}/components/apps
    ${FW}/components/apps
    ${FW}/components/bsp_extra/include
    ${FW}/managed_components/chmorgan__esp-file-iterator/include
)

add_library(ls_harness STATIC
    ${FW}/components/lakeshark/board/ls_lora_iq.c
    harness/ls_test.c
    harness/shim_impl.c
    shims/pagers_settings_fake.c
    shims/freertos_shim.c
    shims/freertos_stack_hwm.c
    shims/spi_shim.c
    shims/ls_trail_host.c
    fixtures/pocsag_gen.c
    fixtures/dmr_gen.c
    ${FW}/components/lakeshark/core/ls_time.c
)
target_include_directories(ls_harness PUBLIC
    ${APP}/dmr
    ${APP}/subghz
    ${FW}/components/lakeshark/core
)
target_compile_definitions(ls_harness PUBLIC LS_TIME_HOST=1)

find_package(Threads REQUIRED)
target_link_libraries(ls_harness PUBLIC Threads::Threads)

enable_testing()

add_executable(test_ble_hid_report tests/test_ble_hid_report.c ../main/ble_hid_report.c)
target_include_directories(test_ble_hid_report PRIVATE ../main)
add_test(NAME test_ble_hid_report COMMAND test_ble_hid_report)
add_executable(test_ble_hid_input tests/test_ble_hid_input.c ../main/ble_hid_input.c)
target_include_directories(test_ble_hid_input PRIVATE ../main ../components/apps)
add_test(NAME test_ble_hid_input COMMAND test_ble_hid_input)
add_executable(test_ble_hid_vt_sink tests/test_ble_hid_vt_sink.c
    ../components/apps/tui/tuilib/tui_core.c ../components/apps/tui/ls_i18n.c)
target_include_directories(test_ble_hid_vt_sink PRIVATE ../components/apps/tui)
target_compile_options(test_ble_hid_vt_sink PRIVATE -O2 -ffunction-sections -fdata-sections)
target_link_options(test_ble_hid_vt_sink PRIVATE -Wl,--gc-sections)
add_test(NAME test_ble_hid_vt_sink COMMAND test_ble_hid_vt_sink)

# The app and node folders may be older than this list. A test that needs a source they do not have
# is an empty target then, neither built nor run.
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/no_test.c "int main(void) { return 0; }\n")
function(ls_add_test name)
    foreach(src ${ARGN})
        if(src MATCHES "/(app-sdk/apps|node)/" AND NOT EXISTS ${src})
            message(STATUS "${name}: ${src} is not in this tree, test left out")
            add_executable(${name} EXCLUDE_FROM_ALL ${CMAKE_CURRENT_BINARY_DIR}/no_test.c)
            return()
        endif()
    endforeach()
    add_executable(${name} tests/${name}.c ${ARGN})
    target_link_libraries(${name} ls_harness m)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

ls_add_test(test_ieee802154)

# LSX, the LakeShark link: two engines over the loopback channel.
set(LS_LSX_SRCS ${FW}/components/apps/tui/ls_lsx.c ${FW}/components/apps/tui/ls_lsx_crypto.c
    ${FW}/components/apps/tui/ls_lsx_loop.c ${FW}/components/apps/tui/ls_lsx_sync.c)
ls_add_test(test_lsx ${LS_LSX_SRCS})
target_include_directories(test_lsx PRIVATE ${FW}/components/apps/tui)

# ROUTINES: the .lsr rule language and its engine, on an injected clock.
set(LS_RT ${FW}/components/apps/tui/routines)
ls_add_test(test_rt_lang ${LS_RT}/rt_lang.c)
target_include_directories(test_rt_lang PRIVATE ${LS_RT})
ls_add_test(test_rt_engine ${LS_RT}/rt_lang.c ${LS_RT}/rt_engine.c ${LS_RT}/rt_day.c)
target_include_directories(test_rt_engine PRIVATE ${LS_RT})
# Each ready made rule through a day that sets it off and one that must not.
ls_add_test(test_rt_examples ${LS_RT}/rt_lang.c ${LS_RT}/rt_engine.c ${LS_RT}/rt_day.c ${LS_RT}/rt_examples.c)
target_include_directories(test_rt_examples PRIVATE ${LS_RT} ${FW}/components/apps/tui ${FW}/components/lakeshark ${FW}/components/lakeshark/apps ${FW}/components/lakeshark/core)
# The service with a board the test plays: adapters, files, steps, dry run.
set(LS_RT_SRCS ${LS_RT}/rt_lang.c ${LS_RT}/rt_engine.c ${LS_RT}/rt_day.c ${LS_RT}/rt_feed.c ${LS_RT}/rt_svc.c ${LS_RT}/rt_examples.c)
ls_add_test(test_rt_svc ${LS_RT_SRCS} ${FW}/components/apps/tui/ls_sweep.c ${FW}/components/apps/tui/ls_rid.c
    ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c ${FW}/components/lakeshark/apps/fm/same.c)
target_include_directories(test_rt_svc PRIVATE ${LS_RT} ${FW}/components/lakeshark/apps ${FW}/components/apps/tui ${FW}/components/lakeshark ${FW}/components/lakeshark/core)
target_compile_definitions(test_rt_svc PRIVATE RT_DIR_CARD="rt_tmp/card/routines" RT_DIR_BOARD="rt_tmp/board/rt"
    RT_FLAG="rt_tmp/board/apps/routines.on" RT_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../data/routines")

ls_add_test(test_radios_status ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/ls_radios_stop.c
    shims/lap_service_none.c shims/ls_compact_none.c)
target_include_directories(test_radios_status PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark)
target_compile_definitions(test_radios_status PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_radios_antenna
    ${FW}/components/lakeshark/board/ls_board_hw.c
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_radios_antenna PRIVATE
    ${FW}/components/lakeshark/board ${FW}/bench/shims)
target_compile_definitions(test_radios_antenna PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_tui_surface ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_tui_surface PRIVATE
    ${FW}/components/apps/tui/tuilib)

ls_add_test(test_term_vt ${FW}/components/apps/tui/ls_vt.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_term_vt PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/apps/tui ${FW}/components/apps/tui/tuilib)

# Box lines and shapes (ls_box.h): masks at every face, stand-ins, terminal codepoints.
ls_add_test(test_tui_box_glyphs ${FW}/components/apps/tui/ls_vt.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_tui_box_glyphs PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/apps/tui ${FW}/components/apps/tui/tuilib)

ls_add_test(test_ws ${FW}/components/apps/tui/ls_ws.c)
target_include_directories(test_ws PRIVATE ${FW}/components/apps/tui)

ls_add_test(test_mdns ${FW}/components/apps/tui/ls_mdns.c)
target_include_directories(test_mdns PRIVATE ${FW}/components/apps/tui)

# Optional private tests, if this tree has any. The file names what it
# registers; this line does not, so it is safe to publish either way.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/private.cmake)
    include(${CMAKE_CURRENT_SOURCE_DIR}/private.cmake)
endif()

ls_add_test(test_fsk_capture
    ${FW}/components/lakeshark/radio/ls_fsk_capture.c
    ${FW}/components/lakeshark/radio/ls_sub_fsk.c)
target_include_directories(test_fsk_capture PRIVATE
    ${FW}/components/lakeshark/radio)

ls_add_test(test_display_dim)
ls_add_test(test_audio_pcm_ring)
target_include_directories(test_audio_pcm_ring PRIVATE ${FW}/components/lakeshark/audio)

set(KLATT ${FW}/components/klatt_tts)
add_library(klatt_tts_host STATIC
    ${KLATT}/klatt-tts/src/config.cc
    ${KLATT}/klatt-tts/src/klatt.cc
    ${KLATT}/klatt-tts/src/phonemes.cc
    ${KLATT}/klatt-tts/src/synth_internal.cc
    ${KLATT}/klatt-tts/src/synth_stream.cc
    ${KLATT}/g2p/src/g2p.cc
    ${KLATT}/g2p/src/g2p_dict.cc
    ${KLATT}/g2p/src/g2p_numbers.cc
    ${KLATT}/g2p/src/g2p_phones.cc
    ${KLATT}/g2p/src/g2p_rules.cc
    ${KLATT}/g2p/src/ipa_tokens.cc)
# BEFORE: the bench-wide include list has its own config.h.
target_include_directories(klatt_tts_host BEFORE
    PUBLIC  ${KLATT}/klatt-tts/include ${KLATT}/g2p/include
    PRIVATE ${KLATT}/klatt-tts/include/tts ${KLATT}/g2p/include/g2p ${KLATT}/g2p/src)
target_compile_definitions(klatt_tts_host PRIVATE LAKESHARK_COMPACT_DICT)
target_compile_options(klatt_tts_host PRIVATE -O2)

ls_add_test(test_speech_engine
    ${FW}/components/lakeshark/audio/speech_engine.cpp
    ${FW}/components/lakeshark/audio/plane_audio.c)
target_include_directories(test_speech_engine PRIVATE ${FW}/components/lakeshark/audio)
target_link_libraries(test_speech_engine klatt_tts_host)
ls_add_test(test_speech_golden ${FW}/components/lakeshark/audio/speech_engine.cpp)
target_include_directories(test_speech_golden PRIVATE ${FW}/components/lakeshark/audio)
target_link_libraries(test_speech_golden klatt_tts_host)
ls_add_test(test_speech_text ${FW}/components/lakeshark/audio/speech_text.c)
target_include_directories(test_speech_text PRIVATE ${FW}/components/lakeshark/audio)
ls_add_test(test_speech_gate ${FW}/components/lakeshark/audio/speech_gate.c)
target_include_directories(test_speech_gate PRIVATE ${FW}/components/lakeshark/audio)

ls_add_test(test_mesh_phrase ${FW}/components/lakeshark/audio/mesh_phrase.c)
ls_add_test(test_mesh_inspect ${FW}/components/meshcore/ls_mesh_inspect.c)
target_include_directories(test_mesh_inspect PRIVATE ${FW}/components/meshcore)
target_include_directories(test_mesh_phrase PRIVATE ${FW}/components/lakeshark/audio)
target_include_directories(test_display_dim PRIVATE
    ${FW}/components/lakeshark/core)
# How late touch reaches the screen: the sampler's gaps and the probe's latency.
ls_add_test(test_touch_lat ${FW}/components/lakeshark/core/touch_lat.c)
target_include_directories(test_touch_lat PRIVATE ${FW}/components/lakeshark/core)
# LS-1246: the screen-off and wake policy itself, against a panel that can
# refuse a brightness write. T-Display-P4: the TUI's own clock drives it.
ls_add_test(test_display_ctl ${FW}/components/lakeshark/core/display_ctl.c)
target_compile_definitions(test_display_ctl PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
target_include_directories(test_display_ctl PRIVATE
    ${FW}/components/lakeshark/core ${FW}/components/lakeshark/board)

ls_add_test(test_tui_chrome
    ${FW}/components/apps/tui/ls_tui_chrome.c
    ${FW}/components/apps/tui/ls_text.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_tui_chrome PRIVATE
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib)

ls_add_test(test_tui_screens
    ${FW}/components/apps/tui/ls_tui_screen.c
    ${LS_TUI_APP_SRCS}
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/ls_tui_chrome.c
    ${FW}/components/apps/tui/ls_theme.c
    tools/lssim_field.c
    ${FW}/components/apps/tui/screens/ext/scr_labs.c
    ${FW}/components/apps/tui/screens/ext/labs_hunt.c
    ${FW}/components/apps/tui/screens/ext/labs_zigbee.c
    ${FW}/components/apps/tui/screens/ext/scr_dect.c ${FW}/components/apps/tui/ls_dect_watch.c
    ${FW}/components/lakeshark/radio/ls_dect.c ${FW}/bench/tools/lssim_dect.c
    tools/lssim_lr.c
    ${FW}/components/apps/tui/ls_zb_watch.c
    ${FW}/components/apps/tui/ls_lora_watch.c
    ${FW}/components/apps/tui/ls_fieldkit.c
    ${FW}/bench/tools/lssim_zb.c
    ${FW}/components/apps/tui/ls_scan_look.c
    ${FW}/components/apps/tui/screens/ext/scr_subghz.c
    ${FW}/components/apps/tui/subghz_presses.c
    ${FW}/app-sdk/lib/lap_press.c
    ${FW}/app-sdk/lib/lap_bits.c
    ${FW}/components/apps/tui/screens/ext/scr_mixrf.c
    ${FW}/components/lakeshark/nfc/nfc_link.c
    ${FW}/components/lakeshark/nfc/nfc_tags.c
    ${FW}/components/lakeshark/nfc/nfc_save.c
    ${FW}/components/lakeshark/nfc/t2t.c
    ${FW}/components/lakeshark/nfc/ndef.c
    ${FW}/components/apps/tui/screens/ext/scr_experiments.c
    ${LS_EXP_PAGE_SRCS}
    ${LS_EXP_SRCS}
    ${FW}/components/apps/tui/ls_extnodes.c
    ${FW}/components/lakeshark/core/ls_nodes.c
    ${FW}/bench/shims/ls_exp_fake.c
    ${FW}/bench/shims/ls_scan_fake.c
    shims/lap_service_none.c
    ${FW}/components/apps/tui/screens/ext/scr_nfc.c
    ${FW}/components/lakeshark/nfc/ls_nfc_suite.c
    ${FW}/components/lakeshark/nfc/nfc_classic.c
    ${FW}/components/apps/tui/screens/ext/scr_journal.c
    ${FW}/components/apps/tui/screens/ext/scr_notes.c
    ${FW}/components/apps/tui/screens/ext/scr_compass.c
    ${FW}/components/apps/tui/ls_fox.c
    ${FW}/components/apps/tui/ls_fox_run.c
    ${FW}/components/apps/tui/ls_rfsim.c
    ${FW}/components/apps/tui/ls_compass_art.c
    ${FW}/components/apps/tui/ls_df.c
    ${FW}/components/apps/tui/ls_df_fit.c
    ${FW}/components/apps/tui/ls_df_band.c
    ${FW}/components/apps/tui/ls_df_cal.c
    ${FW}/components/apps/tui/ls_df_hits.c
    ${FW}/components/apps/tui/ls_df_view.c
    ${FW}/components/apps/tui/ls_sun.c
    tools/lssim_dfs.c
    ${FW}/components/apps/tui/ls_compass_live.c
    ${FW}/components/apps/tui/ls_compass_learn.c
    ${FW}/components/apps/tui/ls_wmm.c
    ${FW}/app-sdk/lib/ls_textbuf.c
    ${FW}/components/apps/tui/ls_keydock.c
    ${FW}/components/apps/tui/ls_notes.c
    ${FW}/components/apps/tui/ls_note_blocks.c
    ${FW}/components/apps/tui/screens/ext/scr_settings.c
    ${FW}/bench/shims/ls_slide_off.c
    ${FW}/components/apps/tui/ls_saver.c
    tools/ls_power_host.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/apps/tui/screens/ext/scr_update.c
    ${FW}/components/apps/tui/ls_voice_opts.c
    ${FW}/components/apps/tui/ls_voice_tray.c
    ${FW}/components/apps/tui/screens/ext/scr_diag.c
    ${FW}/components/apps/tui/screens/ext/scr_bootlog.c
    ${FW}/components/lakeshark/core/ls_bootlog.c
    shims/ls_bootlog_fake.c
    ${FW}/components/apps/tui/ls_desk_host.c
    ${FW}/components/apps/tui/screens/ext/scr_terminal.c
    ${FW}/components/lakeshark/core/ls_vitals.c
    ${FW}/components/lakeshark/core/ls_trend.c
    ${FW}/components/lakeshark/core/ls_version.c
    ${FW}/components/lakeshark/core/ls_safe_mode.c
    ${FW}/components/lakeshark/board/ls_haptic.c
    ${FW}/components/apps/tui/screens/ext/scr_rec.c
    ${FW}/components/apps/tui/screens/ext/scr_falls.c
    ${FW}/components/apps/tui/ls_c6_wf.c
    ${FW}/components/apps/tui/ls_falls_range.c
    ${FW}/components/apps/tui/ls_tune_to.c
    ${FW}/components/apps/tui/ls_c6_source.c
    ${FW}/components/apps/tui/ls_c6_run.c
    ${FW}/components/apps/tui/ls_rtl_run.c
    ${FW}/components/apps/tui/screens/main/scr_home.c
    ${FW}/components/apps/tui/ls_home_layout.c
    ${APP}/fm/fm_tone.c
    ${APP}/acars/acars_app.c
    ${FW}/components/apps/tui/screens/main/scr_fm.c
    ${FW}/components/apps/tui/ls_square_tune.c
    ${FW}/components/apps/tui/ls_square_list.c
    ${FW}/components/apps/tui/screens/main/fm_band.c
    ${FW}/components/apps/tui/screens/main/fm_chart.c
    ${APP}/fm/fm_memory.c
    ${FW}/components/apps/tui/rx_panels/rx_pages.c
    ${FW}/components/apps/tui/rx_panels/rx_tape.c
    ${FW}/components/apps/tui/screens/main/fm_same_view.c
    ${FW}/components/apps/tui/screens/main/fm_aprs_view.c
    ${FW}/components/apps/tui/screens/main/fm_ais_view.c
    ${APP}/fm/same.c
    ${APP}/fm/same_store.c
    ${APP}/fm/ais.c
    ${APP}/fm/ais_store.c
    ${APP}/fm/aprs_store.c
    ${APP}/fm/aprs.c
    ${FW}/components/apps/tui/screens/main/scr_adsb.c
    ${FW}/components/apps/tui/ls_follow.c
    ${FW}/components/apps/tui/ls_map_motion.c
    ${APP}/fm/fm_mode_label.c
    ${APP}/adsb/adsb_state.c
    ${APP}/p25/p25_health.c
    ${FW}/components/lakeshark/radio/radio_endpoint.c
    ${FW}/components/lakeshark/radio/radio_health.c
    shims/fm_pager_voice_fake.c
    shims/ls_inbox_none.c)
target_include_directories(test_tui_screens PRIVATE
    ${LS_TUI_APP_INCLUDES}
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark
    ${FW}/components/lakeshark/radio
    ${APP}/p25
    ${APP}/rec
    ${APP}/subghz
    ${FW}/bench/shims)

ls_add_test(test_experiments
    ${LS_EXP_SRCS}
    ${FW}/components/apps/tui/ls_geo.c
    ${FW}/components/apps/tui/ls_extnodes.c
    ${FW}/components/lakeshark/core/ls_nodes.c
    ${FW}/bench/shims/ls_location_none_fake.c)
target_include_directories(test_experiments PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark/core)

# The pages' layout and lists, and every experiment over the simulator's air.
ls_add_test(test_exp_kit ${FW}/components/apps/tui/experiments/exp_ui.c
    ${FW}/components/apps/tui/experiments/sonde_math.c
    ${FW}/components/apps/tui/experiments/rs41_store.c
    ${FW}/components/apps/tui/tuilib/tui_core.c)
target_include_directories(test_exp_kit PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_exp_air
    ${LS_EXP_SRCS}
    tools/lssim_exp_air.c
    shims/ls_exp_fake.c
    fixtures/pocsag_gen.c
    ${FW}/components/apps/tui/ls_geo.c
    ${FW}/bench/shims/ls_scan_fake.c
    ${FW}/components/apps/tui/ls_extnodes.c
    ${FW}/components/lakeshark/core/ls_nodes.c)
target_include_directories(test_exp_air PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark/core
    ${APP}/adsb ${FW}/components/apps/tui)
target_compile_definitions(test_exp_air PRIVATE LSSIM_AIR=1 PROFILE_PATH="p25_add_test.txt")

# lap_heard's records over the same air (App API 2.18; skipped where the call is not there).
if(EXISTS ${FW}/components/apps/tui/experiments/exp_heard.c)
    ls_add_test(test_exp_heard
        ${LS_EXP_SRCS}
        ${FW}/components/apps/tui/experiments/exp_heard.c
        tools/lssim_exp_air.c
        shims/ls_exp_fake.c
        fixtures/pocsag_gen.c
        ${FW}/components/apps/tui/ls_geo.c
        ${FW}/bench/shims/ls_scan_fake.c
        ${FW}/components/apps/tui/ls_extnodes.c
        ${FW}/components/lakeshark/core/ls_nodes.c)
    target_include_directories(test_exp_heard PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark/core
        ${APP}/adsb ${FW}/components/apps/tui)
    target_compile_definitions(test_exp_heard PRIVATE LSSIM_AIR=1 PROFILE_PATH="p25_heard_test.txt")
endif()

ls_add_test(test_exp_dfm17
    ${FW}/components/lakeshark/dsp/fsk_bits.c
    ${FW}/components/apps/tui/experiments/dfm_decode.c
    ${FW}/components/apps/tui/experiments/exp_dfm17.c
    ${FW}/components/apps/tui/experiments/rs41_store.c
    ${FW}/components/apps/tui/ls_experiments.c
    ${FW}/components/apps/tui/ls_geo.c)
target_include_directories(test_exp_dfm17 PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/apps/tui/experiments ${FW}/components/lakeshark/dsp)
target_compile_definitions(test_exp_dfm17 PRIVATE LS_SX_IQ_HOST=1)

ls_add_test(test_exp_pagers
    ${FW}/components/apps/tui/ls_experiments.c
    ${FW}/components/apps/tui/experiments/exp_pagers.c
    ${FW}/components/apps/tui/experiments/pager_recon.c
    ${APP}/fm/pocsag.c
    ${FW}/components/lakeshark/rx/ls_rx_head.c ${FW}/components/lakeshark/rx/rx_pocsag.c)
target_include_directories(test_exp_pagers PRIVATE ${FW}/components/lakeshark/rx
    ${LS_TUI_APP_INCLUDES} ${FW}/components/apps/tui/experiments)

ls_add_test(test_exp_p25site
    ${FW}/components/apps/tui/ls_experiments.c
    ${FW}/components/apps/tui/experiments/exp_p25site.c
    ${FW}/components/apps/tui/experiments/p25_sitefind.c)
target_include_directories(test_exp_p25site PRIVATE
    ${LS_TUI_APP_INCLUDES} ${FW}/components/apps/tui/experiments)

ls_add_test(test_exp_survey
    ${FW}/components/apps/tui/ls_experiments.c
    ${FW}/components/apps/tui/experiments/exp_rf.c
    ${FW}/components/apps/tui/experiments/exp_survey.c)
target_include_directories(test_exp_survey PRIVATE ${LS_TUI_APP_INCLUDES})
# BURST SCOPE, CARRIER LEVEL and IRIDIUM BURSTS are SD apps
# (app-sdk/apps/burst, carrier, iridium): their engines as the apps build them.
ls_add_test(test_burst_app ${FW}/app-sdk/apps/burst/scope.c)
target_include_directories(test_burst_app PRIVATE ${FW}/app-sdk/apps/burst)
# its transmissions and senders, from made-up I/Q
ls_add_test(test_burst_air ${FW}/app-sdk/apps/burst/scope.c ${FW}/app-sdk/apps/burst/air.c ${FW}/app-sdk/lib/lap_due.c)
target_include_directories(test_burst_air PRIVATE ${FW}/app-sdk/apps/burst ${FW}/app-sdk/lib)
# WIFI WATCH (app-sdk/apps/wifi_watch): its engine and the shared 802.11
# reader (app-sdk/lib/lap_dot11.c) on made-up frames.
ls_add_test(test_wifi_watch_core ${FW}/app-sdk/apps/wifi_watch/watch_core.c ${FW}/app-sdk/apps/wifi_watch/guard.c
    ${FW}/app-sdk/lib/lap_lanes.c ${FW}/app-sdk/lib/lap_dot11.c)
target_include_directories(test_wifi_watch_core PRIVATE ${FW}/app-sdk/apps/wifi_watch ${FW}/app-sdk/lib ${FW}/app-sdk/include)
# WIFI SURVEY (app-sdk/apps/wifi_survey): its recorder core, the WiGLE CSV
# LINK's SURVEY tab wrote (moved into the app on 2026-11-15).
ls_add_test(test_wifi_survey_rec ${FW}/app-sdk/apps/wifi_survey/survey_rec.c ${FW}/app-sdk/lib/lap_dot11.c)
target_include_directories(test_wifi_survey_rec PRIVATE ${FW}/app-sdk/apps/wifi_survey ${FW}/app-sdk/lib ${FW}/app-sdk/include)
# its rooms: how well one network reaches each, before and after
ls_add_test(test_wifi_rooms ${FW}/app-sdk/apps/wifi_survey/rooms.c)
target_include_directories(test_wifi_rooms PRIVATE ${FW}/app-sdk/apps/wifi_survey)
# BUGHUNT (app-sdk/apps/bughunt): its detection core on synthetic RSSI
# timelines, Bluetooth adverts (its tag engine, bh_tags.c) and 802.11 frames;
# HUNT's burst timing and SDR spectrum helpers (bh_hunt.c).
ls_add_test(test_bughunt_core ${FW}/app-sdk/apps/bughunt/bh_core.c ${FW}/app-sdk/apps/bughunt/bh_tags.c ${FW}/app-sdk/apps/bughunt/bh_hunt.c ${FW}/app-sdk/lib/lap_dot11.c)
target_include_directories(test_bughunt_core PRIVATE ${FW}/app-sdk/apps/bughunt ${FW}/app-sdk/lib ${FW}/app-sdk/include)
ls_add_test(test_bughunt_place ${FW}/app-sdk/apps/bughunt/bh_place.c ${FW}/app-sdk/apps/bughunt/bh_core.c ${FW}/app-sdk/apps/bughunt/bh_tags.c ${FW}/app-sdk/lib/lap_dot11.c)
target_include_directories(test_bughunt_place PRIVATE ${FW}/app-sdk/apps/bughunt ${FW}/app-sdk/lib ${FW}/app-sdk/include)
ls_add_test(test_bughunt_window ${FW}/app-sdk/apps/bughunt/bh_window.c)
target_include_directories(test_bughunt_window PRIVATE ${FW}/app-sdk/apps/bughunt ${FW}/app-sdk/include)

ls_add_test(test_carrier_app ${FW}/app-sdk/apps/level/meter.c)
target_include_directories(test_carrier_app PRIVATE ${FW}/app-sdk/apps/level)
ls_add_test(test_morse_app ${FW}/app-sdk/apps/morse/morse_core.c)
target_include_directories(test_morse_app PRIVATE ${FW}/app-sdk/apps/morse)
ls_add_test(test_sentry_app ${FW}/app-sdk/apps/sentry/sentry_log.c)
target_include_directories(test_sentry_app PRIVATE ${FW}/app-sdk/apps/sentry)
ls_add_test(test_spectre_app ${FW}/app-sdk/apps/spectre/sp_core.c)
target_include_directories(test_spectre_app PRIVATE ${FW}/app-sdk/apps/spectre)
ls_add_test(test_iridium_app ${FW}/app-sdk/apps/iridium/irid.c ${FW}/app-sdk/lib/lap_pass.c ${FW}/app-sdk/lib/lap_fft.c)
target_include_directories(test_iridium_app PRIVATE ${FW}/app-sdk/apps/iridium ${FW}/app-sdk/lib)
ls_add_test(test_wifi_energy_app ${FW}/app-sdk/apps/wifi_energy/energy.c ${FW}/app-sdk/lib/lap_beat.c)
target_include_directories(test_wifi_energy_app PRIVATE ${FW}/app-sdk/apps/wifi_energy ${FW}/app-sdk/lib)
# The shared offline translator (components/apps/tui/xlate, used by MESH and MESHTASTIC): Spanish -> English
# translator and language detection, with the generated lexicon.
set(LS_XLATE_SRCS ${FW}/components/apps/tui/xlate/mt_xlate.c ${FW}/components/apps/tui/xlate/mt_xlate_lang.c ${FW}/components/apps/tui/xlate/mt_xlate_names.c)
# The board's half of these wants its locks, card and pins: the loader's tests, which
# are built with ESP_PLATFORM, take the plain half.
foreach(plain IN ITEMS apps/tui/ls_extnodes lakeshark/core/ls_nodes apps/tui/ls_inbox apps/tui/ls_lap_pins
        apps/tui/ls_lap_map apps/tui/ls_lap_nodes lakeshark/apps/subghz/subghz_file)
    get_filename_component(name ${plain} NAME)
    add_library(${name}_obj OBJECT ${FW}/components/${plain}.c)
    target_include_directories(${name}_obj PRIVATE ${FW}/components/apps/tui ${FW}/components/lakeshark ${FW}/components/lakeshark/core
        ${FW}/components/lakeshark/board ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/apps/subghz
        ${FW}/components/libcarto/upstream/include ${FW}/components/cartocore/include)
endforeach()
add_library(ls_xlate_obj OBJECT ${LS_XLATE_SRCS} ${FW}/components/apps/tui/xlate/mt_xlate_api.c ${FW}/components/apps/tui/ls_xlate.c)
target_include_directories(ls_xlate_obj PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_mt_xlate ${LS_XLATE_SRCS})
target_include_directories(test_mt_xlate PRIVATE ${FW}/components/apps/tui/xlate)
# The other languages (pt fr de it nl), read from the card files in lang/.
ls_add_test(test_mt_xlate_lang ${LS_XLATE_SRCS})
target_include_directories(test_mt_xlate_lang PRIVATE ${FW}/components/apps/tui/xlate)
target_compile_definitions(test_mt_xlate_lang PRIVATE MT_LANG_DIR="${FW}/app-sdk/apps/meshtastic/lang")
# Its protocol messages (waypoints, neighbour info, store and forward, the
# channel-set link, replies and reactions) against the protobuf field numbers.
ls_add_test(test_mt_proto ${FW}/app-sdk/apps/meshtastic/mt_proto.c ${FW}/app-sdk/lib/lap_crypt.c
    ${FW}/app-sdk/apps/meshtastic/mt_pki.c ${FW}/app-sdk/apps/meshtastic/mt_region.c)
target_include_directories(test_mt_proto PRIVATE ${FW}/app-sdk/apps/meshtastic ${FW}/app-sdk/lib)
# SCAN: the preset table, default slots, dwell scheduler and stats table.
ls_add_test(test_mt_scan ${FW}/app-sdk/apps/meshtastic/mt_scan.c ${FW}/app-sdk/apps/meshtastic/mt_proto.c
    ${FW}/app-sdk/lib/lap_crypt.c ${FW}/app-sdk/apps/meshtastic/mt_pki.c
    ${FW}/app-sdk/apps/meshtastic/mt_region.c)
target_include_directories(test_mt_scan PRIVATE ${FW}/app-sdk/apps/meshtastic ${FW}/app-sdk/lib)

ls_add_test(test_exp_lr433
    ${LS_EXP_SRCS}
    ${FW}/components/apps/tui/ls_geo.c
    ${FW}/bench/shims/ls_scan_fake.c
    ${FW}/bench/shims/ls_exp_others_fake.c
    ${FW}/components/apps/tui/ls_extnodes.c
    ${FW}/components/lakeshark/core/ls_nodes.c
    ${FW}/bench/shims/ls_location_none_fake.c)
target_include_directories(test_exp_lr433 PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark/core)

add_executable(test_lr433_meter_iq tests/test_lr433_meter_iq.c
    ${FW}/components/apps/tui/experiments/lr433_dec.c)
target_include_directories(test_lr433_meter_iq PRIVATE ${FW}/components/apps/tui/experiments)
target_compile_options(test_lr433_meter_iq PRIVATE -UNDEBUG)
target_link_libraries(test_lr433_meter_iq PRIVATE m)
add_test(NAME test_lr433_meter_iq COMMAND test_lr433_meter_iq)

# ISM: lr433's decoders behind an SDR front end (rec_ism.c).
ls_add_test(test_rec_ism ${APP}/rec/rec_ism.c ${APP}/rec/rec_fsk.c
    ${FW}/components/apps/tui/experiments/lr433_dec.c)
target_include_directories(test_rec_ism PRIVATE ${LS_TUI_APP_INCLUDES})

# METERS: the store, rate of change and the pins file.
ls_add_test(test_meters ${FW}/components/apps/tui/ls_meters.c
    ${FW}/components/apps/tui/experiments/lr433_dec.c)
target_include_directories(test_meters PRIVATE ${LS_TUI_APP_INCLUDES})

# METERS in Europe: the Wireless M-Bus store and its receiver over a scripted LoRa chip.
ls_add_test(test_wmbus ${FW}/components/apps/tui/ls_wmbus.c
    ${FW}/components/apps/tui/experiments/exp_wmbus.c ${FW}/app-sdk/lib/lap_meter.c)
target_include_directories(test_wmbus PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_sensor_history
    ${FW}/components/apps/tui/experiments/sensor_history.c
    ${FW}/components/apps/tui/experiments/lr433_dec.c)
target_include_directories(test_sensor_history PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_sensor_history_io
    ${FW}/components/apps/tui/experiments/sensor_history.c
    ${FW}/components/apps/tui/experiments/lr433_history.c
    ${FW}/components/apps/tui/experiments/lr433_dec.c)
target_include_directories(test_sensor_history_io PRIVATE ${LS_TUI_APP_INCLUDES})
target_compile_definitions(test_sensor_history_io PRIVATE LS_SENSOR_HISTORY_TEST=1
    LS_SENSOR_ROOT="${CMAKE_CURRENT_BINARY_DIR}/sensor-history-io")

ls_add_test(test_tui_router
    shims/lora_absent.c
    ${FW}/components/apps/tui/ls_square_list.c ${FW}/components/apps/tui/ls_geo.c ${FW}/components/apps/tui/ls_text.c
    ${LS_TUI_APP_SRCS}
    shims/tui_app_air_shim.c shims/ls_inbox_none.c
    ${FW}/components/apps/tui/ls_tui_screen.c
    ${FW}/components/apps/tui/ls_tui_chrome.c
    ${FW}/components/apps/tui/ls_deskui.c   # OPTIONS opens as a desk popup (desk pass)
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_tui_router PRIVATE
    ${LS_TUI_APP_INCLUDES}
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/bench/shims
    ${FW}/components/lakeshark)

ls_add_test(test_trend
    ${FW}/components/lakeshark/core/ls_trend.c)
target_include_directories(test_trend PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_text
    ${FW}/components/apps/tui/ls_text.c)
target_include_directories(test_text PRIVATE
    ${FW}/components/apps/tui)

ls_add_test(test_tui_p25_screen
    shims/lora_absent.c
    ${FW}/components/apps/tui/ls_tui_screen.c
    ${LS_TUI_APP_SRCS}
    shims/tui_app_air_shim.c shims/ls_inbox_none.c
    ${FW}/components/apps/tui/screens/main/scr_p25.c
    ${FW}/components/apps/tui/ls_volume.c
    ${FW}/components/apps/tui/ls_talk.c ${FW}/components/apps/tui/ls_talk_poll.c ${FW}/components/apps/tui/ls_talk_view.c
    ${FW}/components/apps/tui/ls_pager_log.c ${FW}/components/apps/tui/ls_pager_view.c ${FW}/components/apps/tui/ls_vdl2_view.c ${FW}/components/lakeshark/rx/vdl2_air.c
    ${FW}/components/apps/tui/ls_square_tune.c
    ${FW}/components/apps/tui/ls_square_list.c
    ${FW}/components/apps/tui/screens/main/scr_p25_desk.c
    ${FW}/components/apps/tui/ls_p25_desk.c
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/apps/tui/screens/main/p25_calls_live.c
    ${FW}/components/apps/tui/ls_tui_chrome.c
    ${FW}/components/apps/tui/ls_theme.c
    ${APP}/p25/p25_tg_observed.c ${APP}/p25/p25_health.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_tui_p25_screen PRIVATE
    ${LS_TUI_APP_INCLUDES}
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark
    ${APP}/p25
    ${FW}/bench/shims)
foreach(boundary ls_lora_hw_lock spi_device_transmit spi_device_polling_transmit
        nvs_set_u8 nvs_set_i8 nvs_set_u32 nvs_set_i32 nvs_set_u64 nvs_commit
        ls_action_call lakeshark_p25_mode_name)
    target_link_options(test_tui_p25_screen PRIVATE "-Wl,--wrap=${boundary}")
endforeach()

ls_add_test(test_tui_waterfall_claim
    ${FW}/components/apps/tui/ls_waterfall.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c
    ${FW}/bench/shims/ls_touch_held_none.c)
target_include_directories(test_tui_waterfall_claim PRIVATE
    ${LS_TUI_APP_INCLUDES})

ls_add_test(test_falls_display
    ${FW}/components/apps/tui/ls_waterfall.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/bench/shims/tui_hw_stubs.c
    ${FW}/bench/shims/ls_touch_held_none.c)
target_include_directories(test_falls_display PRIVATE
    ${LS_TUI_APP_INCLUDES})

target_compile_definitions(test_falls_display PRIVATE LS_TUI_CORNER_STUB=1 LS_WF_SETTINGS_FAKE=1)

ls_add_test(test_tui_waterfall_scale
    ${FW}/components/apps/tui/ls_waterfall.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/bench/shims/tui_hw_stubs.c
    ${FW}/bench/shims/ls_touch_held_none.c)
target_include_directories(test_tui_waterfall_scale PRIVATE
    ${LS_TUI_APP_INCLUDES})

ls_add_test(test_tui_waterfall_stall
    ${FW}/components/apps/tui/ls_waterfall.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c
    ${FW}/bench/shims/ls_touch_held_none.c)
target_include_directories(test_tui_waterfall_stall PRIVATE
    ${LS_TUI_APP_INCLUDES})
ls_add_test(test_wf_span_mark
    ${FW}/components/apps/tui/ls_waterfall.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/bench/shims/tui_hw_stubs.c
    ${FW}/bench/shims/ls_touch_held_none.c)
target_include_directories(test_wf_span_mark PRIVATE
    ${LS_TUI_APP_INCLUDES})
foreach(wf_test test_falls_display test_tui_waterfall_claim test_tui_waterfall_scale test_tui_waterfall_stall test_wf_span_mark)
    target_compile_definitions(${wf_test} PRIVATE LS_WF_NO_TOUCH=1)
endforeach()
target_compile_definitions(test_wf_span_mark PRIVATE LS_TUI_CORNER_STUB=1 LS_WF_SETTINGS_FAKE=1 LS_TUI_IMAGE_STUB=1)

ls_add_test(test_lr_wf_session
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c
    ${FW}/components/lakeshark/dsp/lr_ddc.c
    ${FW}/bench/shims/lr_wf_wide_stubs.c
    ${APP}/p25/lr2021_iq_queue.c)
# The same session on the T-Display's SX1262, and that chip's 125k channel.
ls_add_test(test_lr_wf_session_sx
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c
    ${FW}/components/lakeshark/dsp/lr_ddc.c
    ${FW}/bench/shims/lr_wf_wide_stubs.c
    ${APP}/p25/lr2021_iq_queue.c)
ls_add_test(test_ls_freq_tx ${FW}/components/lakeshark/board/ls_freq_tx.c
    ${FW}/components/lakeshark/radio/bits_mod.c)
ls_add_test(test_ls_lora_hop ${FW}/components/lakeshark/board/ls_lora_hop.c)
ls_add_test(test_sx_sign_wide ${FW}/components/lakeshark/radio/burst_trig.c
    ${FW}/components/lakeshark/dsp/spectrum.c)
# Wide mode of the same session: 576k IQ8 route, lr_ddc to 125k, switching.
ls_add_test(test_lr_wf_wide
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c
    ${FW}/components/lakeshark/dsp/lr_ddc.c
    ${APP}/p25/lr2021_iq_queue.c)
# The session lock: readers and starts wait while a stop frees the session.
ls_add_test(test_lr_wf_lock
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c
    ${FW}/components/lakeshark/dsp/lr_ddc.c
    ${FW}/bench/shims/lr_wf_wide_stubs.c
    ${APP}/p25/lr2021_iq_queue.c)
# In-session retune (P25 grant follow) and the WIDE SPAN spectrum feed.
ls_add_test(test_lr_wf_retune
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c
    ${FW}/components/lakeshark/dsp/lr_ddc.c
    ${APP}/p25/lr2021_iq_queue.c)
ls_add_test(test_lr_iq_spectrum ${FW}/components/lakeshark/dsp/spectrum.c)
# -O2 like the firmware's dsp/ sources, so the timing note is meaningful.
ls_add_test(test_lr_ddc ${FW}/components/lakeshark/dsp/lr_ddc.c)
target_compile_options(test_lr_ddc PRIVATE -O2)
# HF demodulators (AM/SAM/USB/LSB/CW, blanker, AGC) on synthesized IQ.
ls_add_test(test_hf_demod ${FW}/components/lakeshark/dsp/hf_demod.c)
target_compile_options(test_hf_demod PRIVATE -O2)
# HF band plan, settings word and the RTL HF path choice.
ls_add_test(test_fm_hf ${APP}/fm/fm_hf.c)
target_include_directories(test_fm_hf PRIVATE ${APP}/fm ${FW}/components/lakeshark/radio)
# The chart under AIS and APRS.
ls_add_test(test_fm_chart ${FW}/components/apps/tui/screens/main/fm_chart.c
    ${FW}/components/apps/tui/tuilib/tui_core.c)
target_compile_definitions(test_fm_chart PRIVATE FM_CHART_MATH_ONLY)
target_include_directories(test_fm_chart PRIVATE ${FW}/components/apps/tui/screens/main
    ${FW}/components/apps/tui ${FW}/components/lakeshark/core)
# The RECEIVER's band view arithmetic, and its memories.
ls_add_test(test_fm_band ${APP}/fm/fm_memory.c ${APP}/fm/fm_hf.c)
target_include_directories(test_fm_band PRIVATE ${APP}/.. ${APP}/fm ${FW}/components/lakeshark/core
    ${FW}/components/apps/tui ${FW}/components/apps/tui/screens/main)
ls_add_test(test_usb_string)
target_include_directories(test_usb_string PRIVATE ${FW}/components/lakeshark/radio)
# The LR2021 taking 26 MHz whole: which bin goes to which column.
ls_add_test(test_lr_wide)
ls_add_test(test_wf_source ${FW}/components/apps/tui/ls_wf_source.c
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/ls_floor.c
    ${FW}/components/lakeshark/dsp/spectrum.c)
target_include_directories(test_wf_source PRIVATE
    ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark
    ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark/apps
    ${APP}/p25)

ls_add_test(test_tui_picker
    ${FW}/components/apps/tui/ls_picker.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c)
target_include_directories(test_tui_picker PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_mixrf_control)
ls_add_test(test_mixrf_live ${FW}/components/lakeshark/nfc/ndef.c
    ${FW}/components/lakeshark/apps/subghz/subghz_file.c)
target_include_directories(test_mixrf_live PRIVATE ${FW}/components/lakeshark/nfc)
ls_add_test(test_mixrf_field)
ls_add_test(test_nfc_tags ${FW}/components/lakeshark/nfc/nfc_link.c ${FW}/components/lakeshark/nfc/nfc_tags.c
    ${FW}/components/lakeshark/nfc/nfc_save.c ${FW}/components/lakeshark/nfc/nfc_classic.c
    ${FW}/components/lakeshark/nfc/ndef.c ${FW}/components/lakeshark/nfc/t2t.c)
target_include_directories(test_nfc_tags PRIVATE
    ${FW}/components/lakeshark/nfc ${FW}/components/lakeshark/board ${FW}/bench/shims)
target_compile_definitions(test_nfc_tags PRIVATE LS_NFC_SUITE_HOST=1 NFC_DIR="nfc_test_out")
ls_add_test(test_nfc_suite ${FW}/components/lakeshark/nfc/nfc_classic.c ${FW}/components/lakeshark/nfc/ndef.c ${FW}/components/lakeshark/nfc/t2t.c)
target_include_directories(test_nfc_suite PRIVATE
    ${FW}/components/lakeshark/nfc ${FW}/components/lakeshark/board)
add_executable(test_nfc_suite_disabled tests/test_nfc_suite.c
    ${FW}/components/lakeshark/nfc/nfc_classic.c ${FW}/components/lakeshark/nfc/ndef.c
    ${FW}/components/lakeshark/nfc/t2t.c)
target_include_directories(test_nfc_suite_disabled PRIVATE
    ${FW}/components/lakeshark/nfc ${FW}/components/lakeshark/board)
target_compile_definitions(test_nfc_suite_disabled PRIVATE CONFIG_LS_LAP_NFC=0)
target_link_libraries(test_nfc_suite_disabled ls_harness m)
add_test(NAME test_nfc_suite_disabled COMMAND test_nfc_suite_disabled)

ls_add_test(test_radio_select
    ${FW}/components/apps/tui/ls_radio_select.c
    ${FW}/components/lakeshark/core/radio_choice.c
    ${FW}/components/apps/tui/ls_picker.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c)
target_include_directories(test_radio_select PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)

ls_add_test(test_options
    ${FW}/components/apps/tui/ls_options.c
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/apps/tui/ls_radio_select.c
    ${FW}/components/lakeshark/core/radio_choice.c
    ${FW}/components/apps/tui/ls_picker.c
    ${FW}/components/apps/tui/ls_numpad.c
    ${FW}/components/apps/tui/ls_keyboard.c
    ${FW}/components/apps/tui/ls_glyph.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c)
target_include_directories(test_options PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_scan_shell
    ${FW}/components/apps/tui/ls_scan_view.c
    ${FW}/components/apps/tui/ls_scan_options.c
    ${FW}/components/apps/tui/ls_options.c
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/apps/tui/ls_radio_select.c
    ${FW}/components/lakeshark/core/radio_choice.c
    ${FW}/components/apps/tui/ls_picker.c
    ${FW}/components/apps/tui/ls_numpad.c
    ${FW}/components/apps/tui/ls_keyboard.c
    ${FW}/components/apps/tui/ls_glyph.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/tools/lssim_scan.c
    ${FW}/bench/shims/tui_hw_stubs.c)
target_include_directories(test_scan_shell PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_tui_keyboard
    ${FW}/components/apps/tui/ls_keyboard.c
    ${FW}/components/apps/tui/ls_glyph.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c
    ${FW}/bench/shims/ls_touch_held_none.c)
target_include_directories(test_tui_keyboard PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_tui_wireless
    ${FW}/components/apps/tui/ls_compass_art.c
    ${FW}/components/apps/tui/ls_deskui.c ${FW}/bench/shims/tui_desk_input_stubs.c   # its desk menu bar (ls_desk_appbar.h)
    ${FW}/bench/shims/ls_touch_held_none.c
    ${FW}/components/apps/tui/screens/ext/scr_wireless.c
    ${FW}/components/apps/tui/ls_link_view.c ${FW}/components/apps/tui/ls_rterm_log.c ${FW}/components/apps/tui/ls_ble_heard.c
    ${FW}/components/apps/tui/ls_ble_names.c
    ${FW}/bench/shims/ls_rterm_fake.c
    ${FW}/app-sdk/lib/qrcodegen.c
    ${FW}/components/apps/tui/ls_wireless_history.c
    ${FW}/components/apps/tui/ls_keyboard.c
    ${FW}/components/apps/tui/ls_glyph.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c)
target_include_directories(test_tui_wireless PRIVATE ${LS_TUI_APP_INCLUDES})
target_sources(test_tui_wireless PRIVATE ${FW}/app-sdk/lib/lap_ids_fmt.c)

ls_add_test(test_slide_pick
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_slide_pick PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_tui_quick
    ${FW}/components/apps/tui/ls_quick.c
    ${FW}/components/apps/tui/ls_action.c
    ${FW}/components/apps/tui/ls_value.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c
    ${FW}/bench/shims/ls_touch_held_none.c)
target_include_directories(test_tui_quick PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_ls_registry
    ${FW}/components/apps/tui/ls_value.c
    ${FW}/components/apps/tui/ls_action.c)
target_include_directories(test_ls_registry PRIVATE ${FW}/components/apps/tui)

ls_add_test(test_ls_ota_core ${FW}/components/lakeshark/core/ls_ota_core.c)
# Official-build signatures (core/ls_official_core.h); the shim is a self-contained SHA-256.
ls_add_test(test_ls_official_core ${FW}/components/lakeshark/core/ls_official_core.c)
target_include_directories(test_ls_official_core BEFORE PRIVATE tests/fault_shims)

set_source_files_properties(${FW}/components/apps/tui/screens/ext/scr_files.c
    PROPERTIES COMPILE_DEFINITIONS ROOT="locker_card"
               INCLUDE_DIRECTORIES "${FW}/bench/tests/subghz_runtime")
# GPS (module `gps`): the screen and the plain maths under it.
set(LS_GPS_APP_SRCS
    ${FW}/components/apps/tui/ls_coords.c
    ${FW}/components/apps/tui/ls_suntimes.c
    ${FW}/components/apps/tui/ls_trip.c
    ${FW}/components/apps/tui/ls_fieldkit.c
    ${FW}/components/apps/tui/ls_fox_walk.c)

add_executable(lssim
    ${FW}/components/apps/tui/ls_slide.c
    ${FW}/components/apps/tui/ls_slide_ui.c
    ${FW}/components/apps/tui/ls_slide_big.c
    ${FW}/components/apps/tui/ls_sheet.c
    ${FW}/components/apps/tui/media_playlist.c
    ${FW}/components/apps/tui/screens/ext/scr_files.c
    ${FW}/components/apps/tui/screens/ext/files_look.c
    ${FW}/components/apps/tui/screens/ext/scr_bootlog.c
    ${FW}/components/lakeshark/core/ls_bootlog.c
    shims/ls_bootlog_fake.c
    tools/lssim_digi.c
    ${FW}/components/apps/tui/screens/ext/scr_digi.c
    ${APP}/digi/digi_engine.c
    ${APP}/digi/digi_ftx_tables.c
    tools/lssim_wireless.c
    ${FW}/components/apps/tui/screens/ext/scr_wireless.c
    ${FW}/components/apps/tui/ls_link_view.c ${FW}/components/apps/tui/ls_rterm_log.c ${FW}/components/apps/tui/ls_ble_heard.c
    ${FW}/bench/shims/ls_rterm_fake.c
    ${FW}/components/apps/tui/ls_wireless_history.c
    shims/pagers_settings_fake.c
    ${FW}/components/apps/tui/screens/ext/scr_music.c
    tools/lssim_music.c
    ${FW}/components/apps/tui/ls_splash.c
    ${FW}/components/apps/tui/ls_splash_world.c
    shims/ls_trail_host.c
    ${FW}/components/apps/tui/ls_wordmark.c
    tools/lssim.c
    tools/lssim_term.c
    ${FW}/components/apps/tui/ls_vt.c
    tools/lssim_ota.c
    ${FW}/components/lakeshark/core/ls_ota_core.c
    tools/lssim_radio_preview.c
    tools/lssim_field.c
    ${FW}/components/apps/tui/screens/ext/scr_upins.c
    ${FW}/components/apps/tui/screens/ext/scr_labs.c
    ${FW}/components/apps/tui/screens/ext/labs_hunt.c
    ${FW}/components/apps/tui/screens/ext/labs_zigbee.c
    ${FW}/components/apps/tui/screens/ext/scr_dect.c ${FW}/components/apps/tui/ls_dect_watch.c
    ${FW}/components/lakeshark/radio/ls_dect.c ${FW}/bench/tools/lssim_dect.c
    tools/lssim_lr.c
    ${FW}/components/apps/tui/ls_zb_watch.c
    ${FW}/components/apps/tui/ls_lora_watch.c
    ${FW}/bench/tools/lssim_zb.c
    ${FW}/components/apps/tui/ls_scan_look.c
    ${FW}/components/apps/tui/screens/ext/scr_subghz.c
    ${FW}/components/apps/tui/subghz_presses.c
    ${FW}/app-sdk/lib/lap_press.c
    ${FW}/app-sdk/lib/lap_bits.c
    ${FW}/components/apps/tui/screens/ext/scr_mixrf.c
    ${FW}/components/lakeshark/nfc/nfc_link.c
    ${FW}/components/lakeshark/nfc/nfc_tags.c
    ${FW}/components/lakeshark/nfc/nfc_save.c
    ${FW}/components/lakeshark/nfc/t2t.c
    ${FW}/components/apps/tui/screens/ext/scr_experiments.c
    ${LS_EXP_PAGE_SRCS}
    ${LS_EXP_SRCS}
    ${FW}/bench/shims/ls_exp_fake.c
    ${FW}/components/apps/tui/screens/ext/scr_nfc.c
    ${FW}/components/lakeshark/nfc/ls_nfc_suite.c
    ${FW}/components/lakeshark/nfc/nfc_classic.c
    ${FW}/components/apps/tui/screens/ext/scr_journal.c
    ${FW}/components/apps/tui/screens/ext/scr_notes.c
    ${FW}/components/apps/tui/screens/ext/scr_compass.c
    ${FW}/components/apps/tui/ls_compass_art.c
    ${FW}/components/apps/tui/ls_df.c
    ${FW}/components/apps/tui/ls_df_fit.c
    ${FW}/components/apps/tui/ls_df_band.c
    ${FW}/components/apps/tui/ls_df_cal.c
    ${FW}/components/apps/tui/ls_df_hits.c
    ${FW}/components/apps/tui/ls_df_view.c
    ${FW}/components/apps/tui/ls_sun.c
    tools/lssim_dfs.c
    ${FW}/components/apps/tui/ls_compass_live.c
    ${FW}/components/apps/tui/ls_compass_learn.c
    ${FW}/components/apps/tui/ls_wmm.c
    ${FW}/app-sdk/lib/ls_textbuf.c
    ${FW}/components/apps/tui/ls_keydock.c
    ${FW}/components/apps/tui/ls_notes.c
    ${FW}/components/apps/tui/ls_note_blocks.c
    ${LS_TUI_APP_SRCS}
    ${FW}/components/apps/tui/ls_tui.c ${FW}/components/apps/tui/ls_font_cyr.c
    ${FW}/components/apps/tui/ls_tui_inset.c
    ${FW}/components/apps/tui/ls_tui_screen.c
    ${FW}/components/apps/tui/ls_tui_chrome.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_14.c
    ${FW}/components/apps/tui/screens/main/scr_home.c
    ${FW}/components/apps/tui/ls_home_layout.c
    ${FW}/components/apps/tui/screens/main/scr_p25.c
    ${FW}/components/apps/tui/ls_volume.c
    ${FW}/components/apps/tui/ls_talk.c ${FW}/components/apps/tui/ls_talk_poll.c ${FW}/components/apps/tui/ls_talk_view.c
    ${FW}/components/apps/tui/ls_pager_log.c ${FW}/components/apps/tui/ls_pager_view.c ${FW}/components/apps/tui/ls_vdl2_view.c ${FW}/components/lakeshark/rx/vdl2_air.c
    ${FW}/components/apps/tui/ls_square_tune.c
    ${FW}/components/apps/tui/ls_square_list.c
    ${FW}/components/apps/tui/screens/main/p25_calls_live.c
    ${APP}/p25/p25_tg_observed.c
    ${APP}/fm/fm_tone.c
    ${APP}/acars/acars_app.c
    ${FW}/components/apps/tui/screens/main/scr_fm.c
    ${FW}/components/apps/tui/screens/main/fm_band.c
    ${FW}/components/apps/tui/screens/main/fm_chart.c
    ${APP}/fm/fm_memory.c
    ${FW}/components/apps/tui/rx_panels/rx_pages.c
    ${FW}/components/apps/tui/rx_panels/rx_tape.c
    ${FW}/components/apps/tui/screens/main/fm_same_view.c
    ${FW}/components/apps/tui/screens/main/fm_aprs_view.c
    ${FW}/components/apps/tui/screens/main/fm_ais_view.c
    ${APP}/fm/same.c
    ${APP}/fm/same_store.c
    ${APP}/fm/ais.c
    ${APP}/fm/ais_store.c
    ${APP}/fm/aprs_store.c
    ${APP}/fm/aprs.c
    ${FW}/components/apps/tui/screens/main/scr_adsb.c
    ${FW}/components/apps/tui/screens/ext/scr_rec.c
    ${FW}/components/apps/tui/screens/ext/scr_diag.c
    ${FW}/components/apps/tui/screens/ext/scr_terminal.c
    ${FW}/components/lakeshark/core/ls_vitals.c
    ${FW}/components/lakeshark/core/ls_trend.c
    ${FW}/components/lakeshark/core/ls_version.c
    ${FW}/components/lakeshark/core/ls_safe_mode.c
    ${FW}/components/lakeshark/board/ls_haptic.c
    ${FW}/components/apps/tui/screens/ext/scr_settings.c
    ${FW}/components/apps/tui/ls_saver.c
    tools/ls_power_host.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/apps/tui/screens/ext/scr_update.c
    ${FW}/components/apps/tui/ls_voice_opts.c
    ${FW}/components/apps/tui/ls_voice_tray.c
    ${FW}/components/apps/tui/screens/ext/scr_gps.c
    ${LS_GPS_APP_SRCS}
    ${FW}/components/apps/tui/ls_map_motion.c
    ${FW}/components/apps/tui/ls_follow.c
    ${FW}/components/apps/tui/screens/ext/scr_map.c
    ${FW}/components/apps/tui/screens/ext/scr_rfsurvey.c
    ${FW}/components/apps/tui/screens/ext/scr_fox.c
    ${FW}/components/apps/tui/ls_rfs.c
    ${FW}/components/apps/tui/ls_rfs_look.c
    ${FW}/components/apps/tui/ls_rfs_run.c
    ${FW}/components/apps/tui/ls_rfsim.c
    ${FW}/components/apps/tui/ls_fox.c
    ${FW}/components/apps/tui/ls_fox_run.c
    ${FW}/components/apps/tui/ls_rfmap.c
    tools/lssim_rfs.c
    ${FW}/components/apps/tui/screens/ext/scr_wardrive.c
    ${FW}/components/apps/tui/wardrive/wd_core.c
    ${FW}/app-sdk/lib/lap_spot.c
    ${FW}/components/apps/tui/wardrive/wd_place.c
    ${FW}/components/apps/tui/wardrive/wd_track.c
    ${FW}/components/apps/tui/wardrive/wd_atlas.c
    ${FW}/components/apps/tui/wardrive/wd_radio.c
    ${FW}/components/apps/tui/wardrive/wd_page_hunt.c
    ${FW}/components/apps/tui/wardrive/wd_page_radio.c
    ${FW}/components/apps/tui/wardrive/wd_page_atlas.c
    ${FW}/components/apps/tui/wardrive/wd_route.c
    ${FW}/components/apps/tui/wardrive/wd_view3d.c
    ${FW}/components/apps/tui/wardrive/wd_replay.c
    tools/lssim_wardrive.c
    tools/lssim_wd_hunt_seed.c
    tools/lssim_wd_atlas_seed.c
    ${FW}/components/apps/tui/screens/ext/scr_party.c
    ${FW}/components/apps/tui/party/party_core.c
    ${FW}/components/apps/tui/party/party_voice.c ${FW}/components/apps/tui/party/party_codec.c
    ${FW}/components/apps/tui/party/party_proto.c
    ${FW}/components/apps/tui/party/party_wd.c
    ${FW}/components/apps/tui/party/party_link_loop.c
    tools/lssim_party.c tools/lssim_party_audio.c
    ${FW}/components/apps/tui/screens/ext/scr_rtltcp.c ${FW}/components/apps/tui/rtltcp/rtltcp_watch.c tools/lssim_rtltcp.c
    ${FW}/components/apps/tui/screens/ext/scr_learn.c ${FW}/components/apps/tui/learn/ln_core.c ${FW}/components/apps/tui/learn/ln_net.c
    ${FW}/components/apps/tui/learn/ln_run.c tools/lssim_learn.c
    ${FW}/components/apps/tui/screens/ext/scr_routines.c ${LS_RT_SRCS} tools/lssim_routines.c
    ${FW}/components/apps/tui/screens/ext/scr_tv.c tools/lssim_tv.c tools/lssim_w16.c
    ${FW}/components/apps/tui/ls_map.c ${FW}/components/apps/tui/ls_maptiles.c
    ${FW}/components/apps/tui/ls_map_ink.c
    ${FW}/components/apps/tui/ls_map_marks.c
    ${FW}/components/apps/tui/ls_map_share.c
    ${FW}/components/apps/tui/ls_stroke.c
    ${FW}/components/apps/tui/screens/ext/scr_falls.c
    ${FW}/components/apps/tui/ls_c6_wf.c
    ${FW}/components/apps/tui/ls_falls_range.c
    ${FW}/components/apps/tui/ls_tune_to.c
    ${FW}/components/apps/tui/ls_c6_source.c
    ${FW}/components/apps/tui/ls_c6_run.c
    ${FW}/components/apps/tui/ls_rtl_run.c
    ${FW}/components/apps/tui/ls_wf_source.c
    ${FW}/components/apps/tui/screens/ext/scr_mesh.c
    ${FW}/components/apps/tui/ls_mesh_tell.c
    ${FW}/components/apps/tui/ls_inbox_mesh.c
    ${FW}/components/apps/tui/screens/ext/scr_radios.c
    ${FW}/components/apps/tui/ls_radios_stop.c
    tools/lssim_mesh.c tools/lssim_exp_air.c fixtures/pocsag_gen.c
    fixtures/vdl2_gen.c ${APP}/vdl2/vdl2.c ${APP}/vdl2/vdl2_burst.c ${APP}/vdl2/vdl2_avlc.c ${APP}/vdl2/vdl2_rs.c
    ${FW}/components/apps/tui/bridge/ls_bridge.c
    ${FW}/components/apps/tui/bridge/ls_bridge_region.c
    ${FW}/components/apps/tui/bridge/ls_bridge_glue.c
    ${FW}/components/apps/tui/bridge/ls_bridge_menu.c
    ${FW}/components/apps/tui/bridge/scr_bridge.c ${FW}/components/apps/tui/xlate/scr_xlate.c
    ${FW}/components/meshcore/ls_mesh_inspect.c
    ${PMT}/upstream/zeromesh_pmtiles.c
    ${CARTO}/src/carto.c
    ${CARTO}/src/framebuffer.c
    ${CARTO}/src/geom.c
    ${CARTO}/src/mvt.c
    ${CARTO}/src/raster.c
    ${CARTO}/src/style.c
    ${FW}/components/apps/tui/ls_value_builtin.c
    ${FW}/components/apps/tui/ls_action_builtin.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${APP}/fm/fm_mode_label.c
    ${APP}/adsb/adsb_state.c
    ${APP}/p25/p25_health.c
    ${FW}/components/lakeshark/core/perf.c
    ${FW}/components/lakeshark/radio/radio_endpoint.c
    ${FW}/components/lakeshark/radio/radio_health.c
    tools/lssim_unload.c ${FW}/components/apps/tui/ls_mod_refs.c
    tools/lssim_state.c tools/lssim_talk.c tools/lssim_wf_tone.c fixtures/nxdn_gen.c)
target_compile_definitions(lssim PRIVATE LN_DIR="learn_sim")
target_compile_definitions(lssim PRIVATE RT_DIR_CARD="rt_sim/routines" RT_DIR_BOARD="rt_sim/board" RT_FLAG="rt_sim/routines.on")
target_compile_definitions(lssim PRIVATE CONFIG_AUDIO_PLAYER_ENABLE_MP3=1 CONFIG_AUDIO_PLAYER_ENABLE_WAV=1 LSSIM_AIR=1
    LS_EXP_DIR="exports" PROFILE_PATH="exports/p25_profile.txt")
# The T-Display's drop-down and page swipes in the preview, not the square board's.
option(LSSIM_SWIPE "lssim with the tall panel's slides" OFF)
if(LSSIM_SWIPE)
    target_compile_definitions(lssim PRIVATE LS_SWIPE_TRIAL=1)
endif()
target_include_directories(lssim PRIVATE
    ${APP}/digi
    ${FW}/components/meshcore
    ${LS_TUI_APP_INCLUDES}
    ${PMT}/upstream
    ${PMT}/compat
    ${CARTO}/include
    ${CARTO}/src
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/apps/tui/rtltcp
    ${LS_RT}
    ${FW}/components/lakeshark
    ${FW}/components/lakeshark/board
    ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark/apps
    ${FW}/components/meshcore
    ${APP}/p25
    ${APP}/rec
    ${APP}/subghz
    ${FW}/bench/harness
    ${FW}/bench/shims)
target_sources(lssim PRIVATE
    tools/lssim_i2c.c
    harness/shim_impl.c
    shims/freertos_shim.c
    shims/freertos_stack_hwm.c)
target_compile_definitions(lssim PRIVATE LS_CALLS_HOST_AUDIO=1 CALL_ARCHIVE_HOST_TEST=1
    CONFIG_LS_BOARD_T_DISPLAY_P4=1
    LS_WF_SOURCE_REAL
    LS_MAP_AUDIT
    LS_RFS_DIR="${CMAKE_CURRENT_BINARY_DIR}/sim-sd/rfsurvey"
    LS_FOX_DIR="${CMAKE_CURRENT_BINARY_DIR}/sim-sd/fox"
    LSSIM_PMTILES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/carto/sample_z12.pmtiles")
# The SDR front-end options (FRONT END in every SDR app). RF LAB is an SD
# app now (app-sdk/apps/rflab); test_rflab checks its measurement.
target_sources(lssim PRIVATE
    ${FW}/components/apps/tui/ls_rffe_ui.c
    ${FW}/components/lakeshark/radio/radio_frontend.c
    shims/rffe_settings_fake.c)
target_sources(lssim PRIVATE ${FW}/components/lakeshark/core/ls_time.c
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/ls_floor.c
    ${FW}/components/lakeshark/dsp/spectrum.c)
target_compile_definitions(lssim PRIVATE LS_TIME_HOST=1 LS_DIGI_ROOT="sdcard/lakeshark" LS_DRONES_ROOT="sdcard/lakeshark" LS_ADSB_LOG_DIR="sdcard/adsb" NFC_DIR="sdcard/nfc" SUBGHZ_CARD="sdcard")
target_link_libraries(lssim m music_decode_host)
target_link_options(lssim PRIVATE -Wl,--wrap=tui_put_str)     # LSSIM_CLIPPED
target_link_options(lssim PRIVATE -Wl,-Map=$<TARGET_FILE_DIR:lssim>/lssim.map)   # tools/mod_unload_check.py
target_link_options(lssim PRIVATE -Wl,--wrap=ls_nfc_suite_snapshot,--wrap=ls_nfc_suite_block)     # LSSIM_NFC
target_link_options(lssim PRIVATE -Wl,--wrap=ls_units_imperial)     # miles on the square screen
target_link_options(lssim PRIVATE -Wl,--wrap=ls_lap_at)     # LSSIM_LAPS
target_sources(lssim PRIVATE tools/lssim_music_layers.c)
target_link_options(lssim PRIVATE -Wl,--wrap=ls_audio_overview_request)
# The desktop shell (components/apps/tui/desk): 'lssim desk'.
set(LS_DESK_SRCS
    ${FW}/app-sdk/lib/qrcodegen.c
    ${FW}/components/apps/tui/desk/ls_desk.c
    ${FW}/components/apps/tui/desk/ls_desk_widgets.c
    ${FW}/components/apps/tui/desk/ls_desk_menu.c
    ${FW}/components/apps/tui/desk/ls_desk_compat.c
    ${FW}/components/apps/tui/desk/ls_desk_shell.c
    ${FW}/components/apps/tui/desk/ls_desk_wall.c
    ${FW}/components/apps/tui/desk/ls_desk_anim.c
    ${FW}/components/apps/tui/desk/ls_desk_props.c
    ${FW}/components/apps/tui/desk/ls_desk_studio.c
    ${FW}/components/apps/tui/desk/ls_desk_items.c
    ${FW}/components/apps/tui/desk/ls_desk_dialogs.c
    ${FW}/components/apps/tui/desk/ls_desk_cpl.c
    ${FW}/components/apps/tui/desk/ls_desk_sheet.c
    ${FW}/components/apps/tui/desk/ls_desk_gadgets.c
    ${FW}/components/apps/tui/desk/ls_desk_home.c
    ${LS_LSX_SRCS} ${FW}/components/apps/tui/ls_lsx_svc.c)
target_sources(lssim PRIVATE ${FW}/components/apps/tui/desk/ls_desk_live.c
    ${FW}/components/apps/tui/desk/ls_desk_cplsys.c)
target_sources(lssim PRIVATE ${LS_DESK_SRCS})
# The desk's window manager over the real router, in a 160x45 grid.
ls_add_test(test_desk_wm
    shims/lora_absent.c
    ${FW}/components/apps/tui/ls_square_list.c ${FW}/components/apps/tui/ls_geo.c ${FW}/components/apps/tui/ls_text.c
    ${LS_TUI_APP_SRCS}
    shims/tui_app_air_shim.c shims/ls_inbox_none.c
    ${LS_DESK_SRCS}
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/apps/tui/ls_tui_screen.c
    ${FW}/components/apps/tui/ls_tui_chrome.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c shims/ls_rterm_line_none.c
    shims/lap_system_none.c shims/desk_cpl_none.c)
target_include_directories(test_desk_wm PRIVATE
    ${LS_TUI_APP_INCLUDES}
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark
    ${FW}/bench/shims)

# Runs the lssim above with -C, which links everything the board registers.
ls_add_test(test_lssim_census)
add_dependencies(test_lssim_census lssim)
target_compile_definitions(test_lssim_census PRIVATE LSSIM_EXE="$<TARGET_FILE:lssim>")

# The store.open action an SD app calls: STORE at that app's card, or the list.
ls_add_test(test_lssim_store_open)
add_dependencies(test_lssim_store_open lssim)
target_compile_definitions(test_lssim_store_open PRIVATE LSSIM_EXE="$<TARGET_FILE:lssim>"
                           LSSIM_BMP="${CMAKE_CURRENT_BINARY_DIR}/store_open.bmp")

# lssim --term driven like a terminal: a key opens FM, a click opens SET, Ctrl-] quits and restores.
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_lssim_term_key COMMAND "${Python3_EXECUTABLE}" -I
             "${CMAKE_CURRENT_SOURCE_DIR}/tools/term_check.py" "$<TARGET_FILE:lssim>" home --keys "1,f,enter" --expect "< HOME FREQS")
    add_test(NAME test_lssim_term_tap COMMAND "${Python3_EXECUTABLE}" -I
             "${CMAKE_CURRENT_SOURCE_DIR}/tools/term_check.py" "$<TARGET_FILE:lssim>" home --tap "SYSTEM, SET " --expect "< HOME SET")
    # CoreP4X's square faces: the keys they draw answer a tap, and the bottom sheet's first key does.
    add_test(NAME test_lssim_square COMMAND "${Python3_EXECUTABLE}" -I
             "${CMAKE_CURRENT_SOURCE_DIR}/tools/square_check.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_square_pages COMMAND "${Python3_EXECUTABLE}" -I
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_square_pages.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_layout_menus COMMAND "${Python3_EXECUTABLE}" -B
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_layout_menus.py")
    if(LSSIM_SWIPE)
        set(slide_posture tall)
    else()
        set(slide_posture square)
        add_test(NAME test_tray_frames COMMAND "${Python3_EXECUTABLE}" -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tray_frames.py" "$<TARGET_FILE:lssim>"
                 "${CMAKE_CURRENT_BINARY_DIR}/tray-frames" --assert-clean)
        if(EXISTS "${FW}/app-sdk/apps/pagers/tests/test_scroll.py")
            add_test(NAME test_pagers_scroll COMMAND "${Python3_EXECUTABLE}" -B
                 "${FW}/app-sdk/apps/pagers/tests/test_scroll.py" "$<TARGET_FILE:lssim>")
        endif()
    endif()
    add_test(NAME test_picker_back COMMAND "${Python3_EXECUTABLE}" -B
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_picker_back.py" "$<TARGET_FILE:lssim>" --build "${slide_posture}")
    if(LSSIM_SWIPE)
        set(options_square -)
    endif()
    add_test(NAME test_options_rules COMMAND "${Python3_EXECUTABLE}" -B
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_options_rules.py" ${options_square} "$<TARGET_FILE:lssim>")
    add_test(NAME test_rf_return COMMAND "${Python3_EXECUTABLE}" -B
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rf_return.py" "$<TARGET_FILE:lssim>" --build "${slide_posture}")
    add_test(NAME test_slide_edges COMMAND "${Python3_EXECUTABLE}" -I
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_slide_edges.py" "$<TARGET_FILE:lssim>" ${slide_posture})
    if(EXISTS "${FW}/app-sdk/apps/morse/tests/test_sim.py")
        add_test(NAME test_morse_sim COMMAND "${Python3_EXECUTABLE}"
                 "${FW}/app-sdk/apps/morse/tests/test_sim.py" "$<TARGET_FILE:lssim>")
    endif()
    if(EXISTS "${FW}/app-sdk/apps/burst/tests/test_sim.py")
        add_test(NAME test_burst_sim COMMAND "${Python3_EXECUTABLE}"
                 "${FW}/app-sdk/apps/burst/tests/test_sim.py" "$<TARGET_FILE:lssim>")
    endif()
endif()

# The desktop feed copies and encodes only the rows ls_tui says changed
# (ls_tui_front_rows_take): windows, a drag, the Start menu, typing, maximize and
# the wheel, every frame checked against a copy of the one before. Exit 2 on a miss.
add_test(NAME test_lssim_rows_audit COMMAND lssim desk -l -F 4
         -x "!fm,~3,D60:1>120:30,!map,~4,C4:59,~2,H6:52,H6:48,@esc,!run,+ab,^,^,W60:30:1,!control,~2,W60:30:2"
         -f 2 -o "${CMAKE_CURRENT_BINARY_DIR}/rows_audit.bmp")
set_tests_properties(test_lssim_rows_audit PROPERTIES ENVIRONMENT "LSSIM_ROWS_AUDIT=1;LSSIM_GRID=200x60")

# MESH driven through lssim: taps, keys and what the mesh stub was asked to send.
ls_add_test(test_lssim_mesh)
add_dependencies(test_lssim_mesh lssim)
target_compile_definitions(test_lssim_mesh PRIVATE LSSIM_EXE="$<TARGET_FILE:lssim>")
ls_add_test(test_lssim_mesh_inspect)
add_dependencies(test_lssim_mesh_inspect lssim)
target_compile_definitions(test_lssim_mesh_inspect PRIVATE LSSIM_EXE="$<TARGET_FILE:lssim>")

ls_add_test(test_lssim_radio_fixtures)
add_dependencies(test_lssim_radio_fixtures lssim)
target_compile_definitions(test_lssim_radio_fixtures PRIVATE
    LSSIM_EXE="$<TARGET_FILE:lssim>"
    RADIO_RENDER="${CMAKE_CURRENT_BINARY_DIR}/radio-fixtures.bmp")

ls_add_test(test_carto_render
    ${CARTO}/src/carto.c
    ${CARTO}/src/framebuffer.c
    ${CARTO}/src/geom.c
    ${CARTO}/src/mvt.c
    ${CARTO}/src/raster.c
    ${CARTO}/src/style.c)
target_include_directories(test_carto_render PRIVATE
    ${CARTO}/include
    ${CARTO}/src)
target_compile_definitions(test_carto_render PRIVATE
    CARTO_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/carto/sample.mvt")
target_link_libraries(test_carto_render m)

ls_add_test(test_pmtiles
    ${PMT}/upstream/zeromesh_pmtiles.c
    ${CARTO}/src/carto.c
    ${CARTO}/src/framebuffer.c
    ${CARTO}/src/geom.c
    ${CARTO}/src/mvt.c
    ${CARTO}/src/raster.c
    ${CARTO}/src/style.c)
target_include_directories(test_pmtiles PRIVATE
    ${PMT}/upstream
    ${PMT}/compat
    ${CARTO}/include
    ${CARTO}/src
    ${FW}/bench/shims)
target_compile_definitions(test_pmtiles PRIVATE
    PMTILES_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/carto/sample_z12.pmtiles")
target_link_libraries(test_pmtiles m)

ls_add_test(test_map
    ${FW}/components/apps/tui/ls_map.c ${FW}/components/apps/tui/ls_maptiles.c
    ${PMT}/upstream/zeromesh_pmtiles.c
    ${CARTO}/src/carto.c
    ${CARTO}/src/framebuffer.c
    ${CARTO}/src/geom.c
    ${CARTO}/src/mvt.c
    ${CARTO}/src/raster.c
    ${CARTO}/src/style.c)
target_include_directories(test_map PRIVATE
    ${FW}/components/apps/tui
    ${PMT}/upstream
    ${PMT}/compat
    ${CARTO}/include
    ${CARTO}/src
    ${FW}/bench/shims)
target_compile_definitions(test_map PRIVATE
    PMTILES_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/carto/sample_z12.pmtiles")
target_link_libraries(test_map m)

ls_add_test(test_tui_transform
    ${FW}/components/apps/tui/ls_tui.c ${FW}/components/apps/tui/ls_font_cyr.c
    ${FW}/components/apps/tui/ls_tui_inset.c
    ${FW}/components/apps/tui/ls_font_list.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_14.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_tui_transform PRIVATE
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)

# With LAKE TV's own picture path, which only a LAKE TV firmware compiles in.
target_compile_definitions(test_tui_transform PRIVATE LS_TUI_TV_VIDEO=1)

add_executable(test_back_sampler tests/test_back_sampler.cpp ${FW}/components/apps/tui/ls_slide.c)
target_include_directories(test_back_sampler PRIVATE ${FW}/components/apps/tui)
add_test(NAME test_back_sampler COMMAND test_back_sampler)

ls_add_test(test_tui_touch ${FW}/components/apps/tui/ls_tui_touch.c)
target_include_directories(test_tui_touch PRIVATE
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)

ls_add_test(test_tui_button_centre
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/ls_touch_none.c)
target_include_directories(test_tui_button_centre PRIVATE
    ${LS_TUI_APP_INCLUDES})

ls_add_test(test_tui_theme ${FW}/components/apps/tui/ls_theme.c)
target_include_directories(test_tui_theme PRIVATE ${FW}/components/apps/tui)

ls_add_test(test_tui_font
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_14.c)
target_include_directories(test_tui_font PRIVATE ${FW}/components/apps/tui)

ls_add_test(test_board_keymap ${FW}/components/lakeshark/board/ls_keymap.c)
target_include_directories(test_board_keymap PRIVATE
    ${FW}/components/lakeshark/board)

ls_add_test(test_tui_render_cost
    shims/lora_absent.c
    ${FW}/components/apps/tui/ls_tui_screen.c
    ${LS_TUI_APP_SRCS}
    shims/tui_app_air_shim.c shims/ls_inbox_none.c
    ${FW}/components/apps/tui/ls_tui.c ${FW}/components/apps/tui/ls_font_cyr.c
    ${FW}/components/apps/tui/ls_tui_inset.c
    ${FW}/components/apps/tui/ls_tui_chrome.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_14.c
    ${FW}/components/apps/tui/screens/main/scr_p25.c
    ${FW}/components/apps/tui/ls_volume.c
    ${FW}/components/apps/tui/ls_talk.c ${FW}/components/apps/tui/ls_talk_poll.c ${FW}/components/apps/tui/ls_talk_view.c
    ${FW}/components/apps/tui/ls_pager_log.c ${FW}/components/apps/tui/ls_pager_view.c ${FW}/components/apps/tui/ls_vdl2_view.c ${FW}/components/lakeshark/rx/vdl2_air.c
    ${FW}/components/apps/tui/ls_square_tune.c
    ${FW}/components/apps/tui/ls_square_list.c
    ${FW}/components/apps/tui/screens/main/scr_p25_desk.c
    ${FW}/components/apps/tui/ls_p25_desk.c
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/apps/tui/screens/main/p25_calls_live.c
    ${APP}/p25/p25_tg_observed.c ${APP}/p25/p25_health.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_link_options(test_tui_render_cost PRIVATE -Wl,--wrap=esp_timer_get_time)
target_include_directories(test_tui_render_cost PRIVATE
    ${LS_TUI_APP_INCLUDES}
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark
    ${FW}/components/lakeshark/board
    ${APP}/p25
    ${FW}/bench/shims)

ls_add_test(test_lora_sx1262
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lora_sx1262 PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_lora_sx1262 PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_lr_iq_routes
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lr_iq_routes PRIVATE ${FW}/components/lakeshark/board ${FW}/bench/shims)
target_compile_definitions(test_lr_iq_routes PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
ls_add_test(test_lr_iq_live_gain
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lr_iq_live_gain PRIVATE ${FW}/components/lakeshark/board ${FW}/bench/shims)
target_compile_definitions(test_lr_iq_live_gain PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
ls_add_test(test_lr_iqagc)
target_include_directories(test_lr_iqagc PRIVATE ${FW}/components/lakeshark/board)
ls_add_test(test_lr_iq_transport)
target_include_directories(test_lr_iq_transport PRIVATE ${FW}/components/lakeshark/board)
ls_add_test(test_lr_iq_wide)
target_include_directories(test_lr_iq_wide PRIVATE ${FW}/components/lakeshark/board)

ls_add_test(test_lr20xx_proto
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lr20xx_proto PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_lr20xx_proto PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

# The 802.15.4 receiver, which only device builds compile: the test includes the driver.
ls_add_test(test_lr2021_zb
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lr2021_zb PRIVATE ${FW}/components/lakeshark/board ${FW}/components/lakeshark ${FW}/bench/shims)
target_compile_definitions(test_lr2021_zb PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_lr20xx_hf_tx
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lr20xx_hf_tx PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_lr20xx_hf_tx PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1 LS_TX_UNLOCKED=1)

ls_add_test(test_lr20xx_clock
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lr20xx_clock PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_lr20xx_clock PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_lora_concurrency
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lora_concurrency PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_lora_concurrency PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_lora_chip_detect
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lora_chip_detect PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_lora_chip_detect PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

# The user pin map (PINS, pins.txt): parse, blocked pins, sharing, per board.
ls_add_test(test_upin ${FW}/components/lakeshark/board/ls_upin.c)
target_include_directories(test_upin PRIVATE ${FW}/components/lakeshark/board ${FW}/bench/shims)
target_compile_definitions(test_upin PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
add_executable(test_upin_nano tests/test_upin.c ${FW}/components/lakeshark/board/ls_upin.c)
target_link_libraries(test_upin_nano ls_harness m)
add_test(NAME test_upin_nano COMMAND test_upin_nano)
target_include_directories(test_upin_nano PRIVATE ${FW}/components/lakeshark/board ${FW}/bench/shims)
target_compile_definitions(test_upin_nano PRIVATE CONFIG_LS_BOARD_P4_NANO=1)

# Where the LoRa radio is wired: the port itself, then the driver with a
# module on the header (issue 11).
ls_add_test(test_lora_port ${FW}/components/lakeshark/board/ls_lora_port.c)
target_include_directories(test_lora_port PRIVATE
    ${FW}/components/lakeshark/board ${FW}/components/lakeshark/core ${FW}/bench/shims)
target_compile_definitions(test_lora_port PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
add_executable(test_lora_port_unlocked tests/test_lora_port.c ${FW}/components/lakeshark/board/ls_lora_port.c)
target_link_libraries(test_lora_port_unlocked ls_harness m)
add_test(NAME test_lora_port_unlocked COMMAND test_lora_port_unlocked)
target_include_directories(test_lora_port_unlocked PRIVATE
    ${FW}/components/lakeshark/board ${FW}/components/lakeshark/core ${FW}/bench/shims)
target_compile_definitions(test_lora_port_unlocked PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1 LS_TX_UNLOCKED=1)
ls_add_test(test_lora_port_driver
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lora_port_driver PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_lora_port_driver PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_lora_keyboard
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lora_keyboard PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_lora_keyboard PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_lora_scan
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lora_scan PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_lora_scan PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_xl9535 ${FW}/components/lakeshark/board/ls_xl9535.c)
target_include_directories(test_xl9535 PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_xl9535 PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_track ${FW}/components/lakeshark/core/ls_track.c)
target_include_directories(test_track PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_gps_storage ${FW}/components/lakeshark/core/ls_track.c)
target_include_directories(test_gps_storage PRIVATE
    ${FW}/bench/tests/gps_shims
    ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark/board)

ls_add_test(test_ls_nodes ${FW}/components/lakeshark/core/ls_nodes.c ${FW}/components/apps/tui/ls_extnodes.c
    ${FW}/components/apps/tui/ls_lap_nodes.c)
target_include_directories(test_ls_nodes PRIVATE ${FW}/components/lakeshark/core ${FW}/components/apps/tui)

# BRIDGE: pairing, tags, the loop guard, the rate and region duty limits.
ls_add_test(test_ls_bridge ${FW}/components/apps/tui/bridge/ls_bridge.c ${FW}/components/apps/tui/bridge/ls_bridge_region.c)
target_include_directories(test_ls_bridge PRIVATE ${FW}/components/apps/tui/bridge)
# BRIDGE glue: the real inbox in, fakes for MeshCore and the MESHTASTIC app.
ls_add_test(test_ls_bridge_run ${FW}/components/apps/tui/bridge/ls_bridge.c ${FW}/components/apps/tui/bridge/ls_bridge_region.c
    ${FW}/components/apps/tui/bridge/ls_bridge_glue.c ${FW}/components/apps/tui/ls_inbox.c ${FW}/components/lakeshark/core/ls_nodes.c)
target_sources(test_ls_bridge_run PRIVATE $<TARGET_OBJECTS:ls_xlate_obj>)
target_include_directories(test_ls_bridge_run PRIVATE ${FW}/components/apps/tui/bridge ${FW}/components/lakeshark/core
    ${FW}/components/apps/tui ${FW}/components/meshcore ${FW}/components/lakeshark/board)
target_compile_definitions(test_ls_bridge_run PRIVATE MT_LANG_DIR="${FW}/app-sdk/apps/meshtastic/lang")
ls_add_test(test_ls_inbox ${FW}/components/apps/tui/ls_inbox.c ${FW}/components/lakeshark/core/ls_nodes.c)
target_sources(test_ls_inbox PRIVATE $<TARGET_OBJECTS:ls_xlate_obj>)
target_include_directories(test_ls_inbox PRIVATE ${FW}/components/lakeshark/core ${FW}/components/apps/tui)
target_compile_definitions(test_ls_inbox PRIVATE MT_LANG_DIR="${FW}/app-sdk/apps/meshtastic/lang")

ls_add_test(test_rlog ${FW}/components/lakeshark/core/ls_rlog.c)
# The 7200-point wrap test checks ordering; fault tests cover durable completion.
if(WIN32)
    target_compile_definitions(test_rlog PRIVATE LS_RLOG_TEST_SYNC=1)
endif()
target_include_directories(test_rlog PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_wordmark
    ${FW}/components/apps/tui/ls_wordmark.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_wordmark PRIVATE
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib)

ls_add_test(test_stroke ${FW}/components/apps/tui/ls_stroke.c)
target_include_directories(test_stroke PRIVATE
    ${FW}/components/apps/tui)

ls_add_test(test_skyplot ${FW}/components/apps/tui/ls_skyplot.c)
target_include_directories(test_skyplot PRIVATE
    ${FW}/components/apps/tui)

ls_add_test(test_tui_inset ${FW}/components/apps/tui/ls_tui_inset.c)
target_include_directories(test_tui_inset PRIVATE
    ${FW}/components/apps/tui)

ls_add_test(test_haptic ${FW}/components/lakeshark/board/ls_haptic.c)
target_include_directories(test_haptic PRIVATE
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_haptic PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

# PARTY's wire format: round trips, refusals, the party code's key, files over a lossy air.
add_executable(test_party_proto tests/test_party_proto.c ${FW}/components/apps/tui/party/party_proto.c)
target_include_directories(test_party_proto PRIVATE ${FW}/components/apps/tui)
target_link_libraries(test_party_proto PRIVATE m)
add_test(NAME test_party_proto COMMAND test_party_proto)
# PARTY's core over the loopback link: roster, pings, merges, filters, own finds, files to the card.
add_executable(test_party_core tests/test_party_core.c tools/lssim_party_audio.c ${FW}/components/apps/tui/party/party_core.c
    ${FW}/components/apps/tui/party/party_voice.c ${FW}/components/apps/tui/party/party_codec.c
    ${FW}/components/apps/tui/party/party_proto.c ${FW}/components/apps/tui/party/party_link_loop.c
    ${FW}/components/lakeshark/core/ls_nodes.c)
target_include_directories(test_party_core PRIVATE ${FW}/components/apps/tui ${FW}/components/lakeshark/core)
target_link_libraries(test_party_core PRIVATE m)
target_link_options(test_party_core PRIVATE -Wl,--wrap=free)
add_test(NAME test_party_core COMMAND test_party_core)

add_executable(test_party_voice tests/test_party_voice.c tools/lssim_party.c tools/lssim_party_audio.c
    ${FW}/components/apps/tui/party/party_core.c ${FW}/components/apps/tui/party/party_proto.c
    ${FW}/components/apps/tui/party/party_link_loop.c ${FW}/components/apps/tui/party/party_codec.c
    ${FW}/components/apps/tui/party/party_voice.c ${FW}/components/apps/tui/party/party_voice_console.c
    ${FW}/components/lakeshark/core/ls_nodes.c)
target_include_directories(test_party_voice PRIVATE shims ${FW}/components/apps/tui ${FW}/components/lakeshark/core)
target_link_libraries(test_party_voice PRIVATE m)
add_test(NAME test_party_voice COMMAND test_party_voice)

ls_add_test(test_coords ${FW}/components/apps/tui/ls_coords.c ${FW}/components/apps/tui/ls_suntimes.c
    ${FW}/components/apps/tui/ls_sun.c ${FW}/components/apps/tui/ls_trip.c)
target_include_directories(test_coords PRIVATE ${FW}/components/apps/tui)

ls_add_test(test_gps_nmea ${FW}/components/lakeshark/board/ls_gps.c
    ${FW}/components/lakeshark/core/ls_uart_claim.c)
target_include_directories(test_gps_nmea PRIVATE
    ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
target_compile_definitions(test_gps_nmea PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_adsb_state ${APP}/adsb/adsb_state.c)
target_include_directories(test_adsb_state PRIVATE ${APP}/adsb ${FW}/bench/shims)

ls_add_test(test_adsb_phantom
    ${APP}/adsb/mode-s.c
    ${APP}/adsb/adsb_decode.c
    ${APP}/adsb/adsb_state.c)
target_include_directories(test_adsb_phantom PRIVATE
    ${APP}/adsb
    ${FW}/components/lakeshark/audio
    ${FW}/bench/shims)

ls_add_test(test_adsb_filter ${APP}/adsb/adsb_state.c ${APP}/adsb/adsb_filter.c)
target_include_directories(test_adsb_filter PRIVATE ${APP}/adsb ${FW}/bench/shims)

ls_add_test(test_air_merge ${APP}/adsb/adsb_state.c ${APP}/adsb/ls_air_id.c)
target_include_directories(test_air_merge PRIVATE ${APP}/adsb ${FW}/bench/shims)

ls_add_test(test_adsb_trust
    ${APP}/adsb/mode-s.c
    ${APP}/adsb/adsb_decode.c
    ${APP}/adsb/adsb_state.c)
target_include_directories(test_adsb_trust PRIVATE
    ${APP}/adsb
    ${FW}/components/lakeshark/audio
    ${FW}/bench/shims)

ls_add_test(test_adsb_df18
    ${APP}/adsb/mode-s.c
    ${APP}/adsb/adsb_decode.c
    ${APP}/adsb/adsb_state.c)
target_include_directories(test_adsb_df18 PRIVATE
    ${APP}/adsb
    ${FW}/components/lakeshark/audio
    ${FW}/bench/shims)

ls_add_test(test_adsb_status
    ${APP}/adsb/mode-s.c
    ${APP}/adsb/adsb_decode.c
    ${APP}/adsb/adsb_state.c)
target_include_directories(test_adsb_status PRIVATE
    ${APP}/adsb
    ${FW}/components/lakeshark/audio
    ${FW}/bench/shims)

ls_add_test(test_modes_chips
    ${APP}/adsb/mode-s.c
    ${APP}/adsb/adsb_decode.c
    ${APP}/adsb/adsb_state.c)
target_include_directories(test_modes_chips PRIVATE
    ${APP}/adsb
    ${FW}/components/lakeshark/audio
    ${FW}/bench/shims)

ls_add_test(test_adsb_source
    ${APP}/adsb/adsb_source.c
    ${APP}/adsb/mode-s.c
    ${APP}/adsb/adsb_decode.c
    ${APP}/adsb/adsb_state.c)
target_include_directories(test_adsb_source PRIVATE
    ${APP}/adsb
    ${FW}/components/lakeshark/audio
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)

ls_add_test(test_adsb_cpr
    ${APP}/adsb/adsb_demo.c
    ${APP}/adsb/mode-s.c
    ${APP}/adsb/adsb_decode.c
    ${APP}/adsb/adsb_state.c
    ${FW}/components/apps/tui/ls_follow.c
    ${FW}/components/apps/tui/ls_map_motion.c)
target_include_directories(test_adsb_cpr PRIVATE
    ${APP}/adsb
    ${FW}/components/apps/tui
    ${FW}/components/lakeshark/audio
    ${FW}/bench/shims)

ls_add_test(test_tui_render_dump
    ${LS_TUI_APP_SRCS}
    ${FW}/components/apps/tui/ls_tui.c ${FW}/components/apps/tui/ls_font_cyr.c
    ${FW}/components/apps/tui/ls_tui_inset.c
    ${FW}/components/apps/tui/ls_tui_screen.c
    ${FW}/components/apps/tui/ls_tui_chrome.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_14.c
    ${FW}/components/apps/tui/screens/main/scr_p25.c
    ${FW}/components/apps/tui/ls_volume.c
    ${FW}/components/apps/tui/ls_talk.c ${FW}/components/apps/tui/ls_talk_poll.c ${FW}/components/apps/tui/ls_talk_view.c
    ${FW}/components/apps/tui/ls_pager_log.c ${FW}/components/apps/tui/ls_pager_view.c ${FW}/components/apps/tui/ls_vdl2_view.c ${FW}/components/lakeshark/rx/vdl2_air.c
    ${FW}/components/apps/tui/ls_square_tune.c
    ${FW}/components/apps/tui/ls_square_list.c
    ${FW}/components/apps/tui/screens/main/scr_p25_desk.c
    ${FW}/components/apps/tui/ls_p25_desk.c
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/apps/tui/screens/main/p25_calls_live.c
    ${APP}/p25/p25_tg_observed.c ${APP}/p25/p25_health.c
    ${FW}/components/apps/tui/screens/main/scr_home.c
    ${FW}/components/apps/tui/ls_home_layout.c
    ${FW}/components/apps/tui/screens/ext/scr_settings.c
    ${FW}/bench/shims/ls_slide_off.c
    ${FW}/components/apps/tui/ls_saver.c
    tools/ls_power_host.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/apps/tui/screens/ext/scr_update.c
    ${FW}/components/apps/tui/ls_voice_opts.c
    ${FW}/components/apps/tui/ls_voice_tray.c
    ${FW}/components/apps/tui/screens/ext/scr_rec.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    shims/lap_service_none.c
    shims/ls_inbox_none.c)
target_sources(test_tui_render_dump PRIVATE
    ${FW}/components/apps/tui/ls_scan_look.c
    ${FW}/components/apps/tui/screens/ext/scr_subghz.c
    ${FW}/components/apps/tui/subghz_presses.c
    ${FW}/app-sdk/lib/lap_press.c
    ${FW}/app-sdk/lib/lap_bits.c)
target_sources(test_tui_render_dump PRIVATE tools/lssim_field.c
    shims/boot_lora_none.c)
target_sources(test_tui_p25_screen PRIVATE tools/lssim_field.c)
foreach(square_target test_tui_p25_screen test_tui_render_cost test_tui_render_dump)
    target_sources(${square_target} PRIVATE tools/no_fm_spectrum.c)
endforeach()
target_sources(test_tui_render_cost PRIVATE tools/lssim_field.c)
target_sources(test_tui_render_cost PRIVATE shims/ls_lora_chip_weak.c)
# CHAT reads the inbox, the translator and the place on MAP; here nobody wrote.
foreach(t test_tui_screens test_tui_render_dump test_tui_p25_screen test_tui_render_cost test_tui_router test_desk_wm)
    target_sources(${t} PRIVATE shims/ls_chat_none.c)
    target_include_directories(${t} PRIVATE ${FW}/components/libcarto/upstream/include)
endforeach()
# The call list and the NXDN page write into the talk log and draw it.
foreach(t test_tui_router test_desk_wm)
    target_sources(${t} PRIVATE ${FW}/components/apps/tui/ls_talk.c ${FW}/components/apps/tui/ls_talk_view.c shims/p25_absent.c)
endforeach()
foreach(t test_tui_p25_screen test_tui_render_cost test_tui_router test_desk_wm)
    target_sources(${t} PRIVATE shims/ls_place_none.c shims/ls_slide_off.c)
endforeach()
foreach(t test_tui_router test_desk_wm)
    target_sources(${t} PRIVATE shims/ls_radio_overlay_none.c)
endforeach()
target_sources(test_tui_screens PRIVATE ${FW}/components/apps/tui/ls_talk.c ${FW}/components/apps/tui/ls_talk_view.c
    ${FW}/components/apps/tui/ls_pager_log.c ${FW}/components/apps/tui/ls_pager_view.c
    ${FW}/components/apps/tui/ls_vdl2_view.c ${FW}/components/lakeshark/rx/vdl2_air.c)
target_include_directories(test_tui_render_dump PRIVATE
    ${LS_TUI_APP_INCLUDES}
    ${FW}/components/libcarto/upstream/include
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark
    ${FW}/components/lakeshark/board
    ${FW}/components/lakeshark/core
    ${APP}/p25
    ${FW}/bench/shims)
# The pages call into every experiment, so all of them go in; the fixture
# registers only one.
set(LS_DUMP_EXP_SRCS ${LS_EXP_SRCS})
list(FILTER LS_DUMP_EXP_SRCS EXCLUDE REGEX "ls_experiments_builtin|/exp_lr433[.]c")
target_sources(test_tui_render_dump PRIVATE
    ${FW}/components/apps/tui/screens/ext/scr_experiments.c
    ${LS_EXP_PAGE_SRCS}
    ${LS_DUMP_EXP_SRCS}
    ${FW}/bench/shims/ls_scan_fake.c
    ${FW}/components/apps/tui/ls_extnodes.c
    ${FW}/components/lakeshark/core/ls_nodes.c
    ${FW}/components/apps/tui/ls_notes.c
    ${FW}/components/lakeshark/core/ls_trend.c
    ${FW}/components/lakeshark/core/ls_vitals.c
    fixtures/sensor_ui_fake.c)
target_compile_definitions(test_tui_render_dump PRIVATE
    LS_SENSOR_HISTORY_TEST=1
    LS_SENSOR_RENDER_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    LS_SENSOR_ROOT="${CMAKE_CURRENT_BINARY_DIR}/sensor-history-render")
target_compile_definitions(test_tui_render_dump PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_pocsag  ${APP}/fm/pocsag.c)
ls_add_test(test_talk_log ${FW}/components/apps/tui/ls_talk.c)
target_include_directories(test_talk_log PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_pocsag_stream ${APP}/fm/pocsag.c
    ${FW}/components/apps/tui/experiments/pager_recon.c)
target_include_directories(test_pocsag_stream PRIVATE
    ${FW}/components/apps/tui/experiments)
ls_add_test(test_fm_mode_label ${APP}/fm/fm_mode_label.c)
ls_add_test(test_fm_mode_handoff ${APP}/fm/fm_mode_handoff.c)
ls_add_test(test_flipper_fm_command
    ${FW}/main/flipper_link.c
    ${FW}/main/flipper_link_aux.c
    ${APP}/fm/fm_mode_label.c)
target_compile_options(test_flipper_fm_command PRIVATE
    -include ${CMAKE_CURRENT_SOURCE_DIR}/shims/flipper_link_host.h)
target_include_directories(test_flipper_fm_command PRIVATE
    ${FW}/components/apps
    ${FW}/components/apps/tui
    ${FW}/components/lakeshark
    ${FW}/components/lakeshark/audio
    ${FW}/components/meshcore
    ${FW}/components/lakeshark/board
    ${FW}/components/lakeshark/core)
ls_add_test(test_fm_lifecycle ${APP}/fm/fm_lifecycle.c)
ls_add_test(test_fm_receive ${APP}/fm/fm_mode_handoff.c)
ls_add_test(test_fm_rx_worker
    ${APP}/fm/fm_rx_worker.c
    ${FW}/components/lakeshark/core/radio_decode_worker.c)
ls_add_test(test_flex ${APP}/fm/flex.c fixtures/flex_gen.c)
ls_add_test(test_rec_storage_label ${APP}/rec/rec_storage_label.c)
ls_add_test(test_rec_unique_name ${APP}/rec/rec_unique_name.c)
add_executable(test_radio_borrow tests/test_radio_borrow.c ${FW}/components/apps/tui/ls_radio_borrow.c)
target_include_directories(test_radio_borrow PRIVATE ${LS_TUI_APP_INCLUDES} ${APP}/rec ${APP}/subghz)
target_compile_definitions(test_radio_borrow PRIVATE LS_RADIO_BORROW_TEST)
add_test(NAME test_radio_borrow COMMAND test_radio_borrow)
ls_add_test(test_files_safety ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/ls_tui_ui.c ${FW}/components/apps/tui/ls_icons.c shims/ls_app_none.c shims/ls_hub_host.c
    ${FW}/components/lakeshark/core/ls_tz.c
    ${FW}/components/apps/tui/screens/ext/files_look.c)
target_include_directories(test_files_safety BEFORE PRIVATE
    ${FW}/bench/tests/files_shims ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark ${APP}/rec)
target_compile_options(test_files_safety PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_files_safety PRIVATE -Wl,--gc-sections)

ls_add_test(test_subghz_nrz_callers ${APP}/subghz/subghz_nrz.c)
ls_add_test(test_rec_list_format ${APP}/rec/rec_list_format.c)
ls_add_test(test_rec_sidecar     ${APP}/rec/rec_sidecar.c)
ls_add_test(test_df_fit ${FW}/components/apps/tui/ls_df_fit.c ${FW}/components/apps/tui/ls_df.c)
target_include_directories(test_df_fit PRIVATE ${LS_TUI_APP_INCLUDES})
# RF SURVEY and FOX HUNT cores.
ls_add_test(test_rfsurvey ${FW}/components/apps/tui/ls_rfs.c)
ls_add_test(test_lora_watch
    ${FW}/components/apps/tui/ls_lora_watch.c)
target_include_directories(test_lora_watch PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_zb_watch
    ${FW}/components/apps/tui/ls_zb_watch.c)
target_include_directories(test_zb_watch PRIVATE ${FW}/components/apps/tui ${FW}/components/lakeshark/board)
# DECT: the decoder `lrb dect` and the DECT app share, and what the app learns.
ls_add_test(test_dect ${FW}/components/lakeshark/radio/ls_dect.c ${FW}/components/apps/tui/ls_dect_watch.c)
set_source_files_properties(tools/lssim_dect.c PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
target_include_directories(test_dect PRIVATE ${FW}/components/apps/tui ${FW}/components/lakeshark/radio fixtures)
ls_add_test(test_rfs_look ${FW}/components/apps/tui/ls_rfs_look.c ${FW}/components/apps/tui/ls_rfs.c)
target_include_directories(test_rfs_look PRIVATE ${LS_TUI_APP_INCLUDES})
target_include_directories(test_rfsurvey PRIVATE ${LS_TUI_APP_INCLUDES})
target_compile_definitions(test_rfsurvey PRIVATE LS_RFS_PLANS_FILE="${FW}/data/rfsurvey/plans.json")
ls_add_test(test_fox ${FW}/components/apps/tui/ls_fox.c ${FW}/components/apps/tui/ls_df_fit.c ${FW}/components/apps/tui/ls_df.c)
target_include_directories(test_fox PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_fox_walk ${FW}/components/apps/tui/ls_fox_walk.c ${FW}/components/apps/tui/ls_fox.c ${FW}/components/apps/tui/ls_df.c ${FW}/components/apps/tui/ls_geo.c)
target_include_directories(test_fox_walk PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_df_band ${FW}/components/apps/tui/ls_df_band.c)
target_include_directories(test_df_band PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_df_cal ${FW}/components/apps/tui/ls_df_cal.c)
target_include_directories(test_df_cal PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_df_hits ${FW}/components/apps/tui/ls_df_hits.c)
target_include_directories(test_df_hits PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_df_beacon ${FW}/components/apps/tui/ls_df_beacon.c)
target_include_directories(test_df_beacon PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_gauge_soc)
target_include_directories(test_gauge_soc PRIVATE ${FW}/components/lakeshark/board)
ls_add_test(test_tz ${FW}/components/lakeshark/core/ls_tz.c)
ls_add_test(test_tdp4_power ${FW}/components/lakeshark/board/ls_board_hw.c)
target_compile_definitions(test_tdp4_power PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1 CONFIG_LS_C6_SDR=1
  CONFIG_ESP_HOSTED_SLAVE_RESET_ONLY_IF_NECESSARY=1)
# M5Stack Tab5: board bring-up against a model of its two PI4IOE expanders,
# and its ST7123 touch. The board itself has never been on this bench.
set(LS_TAB5_DEFS CONFIG_LS_BOARD_M5_TAB5=1 CONFIG_LS_PANEL_RUNTIME=1
    CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_CLK_SLOT_1=12 CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_CMD_SLOT_1=13
    CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D0_SLOT_1=11 CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D1_4BIT_BUS_SLOT_1=10
    CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D2_4BIT_BUS_SLOT_1=9 CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D3_4BIT_BUS_SLOT_1=8)
ls_add_test(test_m5_tab5_board ${FW}/components/lakeshark/board/ls_board_hw.c
    ${FW}/components/lakeshark/board/ls_pio.c ${FW}/components/lakeshark/board/ls_pins.c)
target_compile_definitions(test_m5_tab5_board PRIVATE ${LS_TAB5_DEFS})
ls_add_test(test_m5_tab5_touch ${FW}/components/lakeshark/board/ls_touch.c)
target_include_directories(test_m5_tab5_touch PRIVATE shims ${FW}/components/lakeshark/board)
target_compile_definitions(test_m5_tab5_touch PRIVATE ${LS_TAB5_DEFS})
ls_add_test(test_w16_tv_stream)
ls_add_test(test_w16_spec)
ls_add_test(test_w16_lora)
target_include_directories(test_w16_lora PRIVATE ${FW}/components/lakeshark/radio)
# Slide controls: the gesture, the settle and the picture.
ls_add_test(test_slide ${FW}/components/apps/tui/ls_slide.c ${FW}/components/apps/tui/ls_sheet.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_slide PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_splash ${FW}/components/apps/tui/ls_splash.c ${FW}/components/apps/tui/ls_splash_world.c
    ${FW}/components/apps/tui/ls_map_ink.c ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_splash PRIVATE shims ${FW}/components/apps/tui)
ls_add_test(test_panel_turn)
target_include_directories(test_panel_turn PRIVATE ${FW}/components/lakeshark/board ${FW}/main)
# M5Stack CoreP4X: power-up against a model of its expander and power manager.
ls_add_test(test_m5_corep4x_touch ${FW}/components/lakeshark/board/ls_touch.c)
target_include_directories(test_m5_corep4x_touch PRIVATE shims ${FW}/components/lakeshark/board)
target_compile_definitions(test_m5_corep4x_touch PRIVATE CONFIG_LS_BOARD_M5_COREP4X=1 CONFIG_LS_PANEL_RUNTIME=1)
ls_add_test(test_m5_corep4x_board ${FW}/components/lakeshark/board/ls_board_hw.c
    ${FW}/components/lakeshark/board/ls_pio.c ${FW}/components/lakeshark/board/ls_pio_m5ioe1.c
    ${FW}/components/lakeshark/board/ls_pins.c)
target_compile_definitions(test_m5_corep4x_board PRIVATE
    CONFIG_LS_BOARD_M5_COREP4X=1 CONFIG_LS_PANEL_RUNTIME=1
    CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_CLK_SLOT_1=43 CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_CMD_SLOT_1=44
    CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D0_SLOT_1=45 CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D1_4BIT_BUS_SLOT_1=46
    CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D2_4BIT_BUS_SLOT_1=47 CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D3_4BIT_BUS_SLOT_1=48)
ls_add_test(test_cache_wb_policy)
target_include_directories(test_cache_wb_policy PRIVATE ${FW}/main)
ls_add_test(test_hosted_board ${FW}/main/ls_hosted_board.c)
target_compile_definitions(test_hosted_board PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1 CONFIG_LS_C6_SDR=1
  CONFIG_ESP_HOSTED_SLAVE_RESET_ONLY_IF_NECESSARY=1)
target_include_directories(test_hosted_board PRIVATE
    ${FW}/main ${FW}/bench/shims/hosted_gpio
    ${FW}/managed_components/espressif__esp_hosted/host)
ls_add_test(test_rec_scout_span  ${APP}/rec/rec_scout_span.c)
ls_add_test(test_rec_space       ${APP}/rec/rec_space.c)
ls_add_test(test_rec_scope ${APP}/rec/rec_scope.c)
target_include_directories(test_rec_scope PRIVATE ${APP}/rec)
ls_add_test(test_rec_lr_iq ${APP}/rec/rec_lr_iq.c ${APP}/rec/rec_lr_ook.c ${APP}/rec/rec_scope.c
    ${APP}/rec/rec_ook_packet.c ${APP}/rec/rec_sidecar.c ${APP}/subghz/subghz_file.c
    ${FW}/components/lakeshark/dsp/fsk_packet.c
    ${APP}/rec/rec_unique_name.c
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_compile_definitions(test_rec_lr_iq PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1
    SX_OOK_PULSES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sx1262_ook_pulses_433331.iq16")
ls_add_test(test_rec_lr_ook ${APP}/rec/rec_lr_ook.c)
target_include_directories(test_rec_lr_ook PRIVATE ${APP}/rec)
ls_add_test(test_rec_fsk ${APP}/rec/rec_fsk.c
    ${FW}/components/lakeshark/radio/ls_sub_fsk.c
    ${FW}/components/lakeshark/radio/ls_fsk_capture.c)
target_include_directories(test_rec_fsk PRIVATE ${FW}/components/lakeshark/radio)
# 2-FSK packets (preamble, sync, CRC) from LR2021 I/Q and from REC's slicer.
# The per-bin noise floor behind BAND's LR I/Q view and its sweep detector.
ls_add_test(test_ls_floor ${FW}/components/lakeshark/dsp/ls_floor.c)
target_include_directories(test_ls_floor PRIVATE ${FW}/components/lakeshark/dsp)
ls_add_test(test_fsk_packet ${FW}/components/lakeshark/dsp/fsk_packet.c ${APP}/rec/rec_fsk.c)
target_include_directories(test_fsk_packet PRIVATE ${FW}/components/lakeshark/dsp)
# The export writes a 2-FSK preset for a demodulated capture, so it needs
# the CC1101 register arithmetic that builds one.
ls_add_test(test_rec_watch ${APP}/rec/rec_watch.c ${APP}/rec/rec_watch_store.c ${APP}/rec/rec_ook24.c
    ${FW}/components/lakeshark/radio/ls_sub_fsk.c
    ${FW}/components/lakeshark/radio/ls_fsk_capture.c)
target_include_directories(test_rec_watch PRIVATE ${FW}/components/lakeshark/radio)
ls_add_test(test_p25_dsp_modes
    ${APP}/p25/dsp_pipeline.c
    ${APP}/p25/p25_cqpsk_controls.c
    ${APP}/p25/p25_demod_mode.c)
ls_add_test(test_p25_dsp_cost ${APP}/p25/dsp_pipeline.c
    ${APP}/p25/p25_cqpsk_controls.c)
ls_add_test(test_p25_cqpsk_controls
    ${APP}/p25/p25_cqpsk_controls.c
    ${APP}/p25/dsp_pipeline.c)
ls_add_test(test_p25_demod_control
    ${APP}/p25/p25_demod_control.c
    ${APP}/p25/p25_qual.c)
ls_add_test(test_p25_cqpsk_baseline
    ${APP}/p25/dsp_pipeline.c
    ${APP}/p25/dsd_symbol.c
    ${APP}/p25/dsd_frame_sync.c
    ${APP}/p25/dsd_filters.c
    ${APP}/p25/p25_cqpsk_controls.c
    ${APP}/p25/p25_tsbk.c
    fixtures/lsm_gen.c)
ls_add_test(test_dsd_ring)
target_include_directories(test_dsd_ring PRIVATE ${APP}/p25)
ls_add_test(test_p25_lr_iq ${APP}/p25/p25_lr_iq.c)
ls_add_test(test_p25_lr_frontend ${APP}/p25/p25_lr_frontend.c)
ls_add_test(test_p25_lr_direct ${APP}/p25/p25_lr_direct.c ${APP}/p25/p25_lr_frontend.c
    ${APP}/p25/dsp_pipeline.c ${APP}/p25/p25_cqpsk_controls.c)
ls_add_test(test_p25_lr_wide ${APP}/p25/p25_lr_wide.c ${APP}/p25/lr2021_iq_queue.c)
target_include_directories(test_p25_lr_wide PRIVATE ${APP}/p25)
add_executable(lr2021_lab tools/lr2021_lab.c)
target_link_libraries(lr2021_lab PRIVATE m)
add_test(NAME lr2021_offline_lab COMMAND lr2021_lab selftest)
add_executable(test_lr2021_iq_queue tests/test_lr2021_iq_queue.c ${APP}/p25/lr2021_iq_queue.c)
target_include_directories(test_lr2021_iq_queue PRIVATE ${APP}/p25)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(test_lr2021_iq_queue PRIVATE Threads::Threads)
endif()
add_test(NAME lr2021_stream_queue COMMAND test_lr2021_iq_queue)
set_tests_properties(lr2021_stream_queue PROPERTIES TIMEOUT 20)
ls_add_test(test_p25_nid)
ls_add_test(test_p25_iq_capture ${APP}/p25/p25_iq_capture_command.c)
ls_add_test(test_p25_acquisition
    ${APP}/p25/p25_acquisition.c
    ${APP}/p25/p25_demod_control.c
    ${APP}/p25/p25_qual.c
    ${APP}/p25/dsp_pipeline.c
    ${APP}/p25/dsd_symbol.c
    ${APP}/p25/dsd_frame_sync.c
    ${APP}/p25/dsd_filters.c
    ${APP}/p25/dsd_main.c
    ${APP}/p25/dsd_dibit.c
    ${APP}/p25/dsd_frame.c
    ${APP}/p25/p25p1_heuristics.c
    ${APP}/p25/p25_cqpsk_controls.c
    ${APP}/p25/p25_tsbk.c
    ${APP}/p25/p25_ess.c
    ${APP}/p25/p25_lcw.c
    ${FW}/components/mbelib/mbelib.c
    fixtures/lsm_gen.c)
target_include_directories(test_p25_acquisition PRIVATE
    ${FW}/components/imbe_vocoder)
target_compile_options(test_p25_acquisition PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_p25_acquisition PRIVATE -Wl,--gc-sections)
get_target_property(_p25_replay_sources test_p25_acquisition SOURCES)
list(REMOVE_AT _p25_replay_sources 0)
add_executable(p25_iq_replay tools/p25_iq_replay.c ${_p25_replay_sources})
target_link_libraries(p25_iq_replay ls_harness m)
target_include_directories(p25_iq_replay PRIVATE ${FW}/components/imbe_vocoder)
target_compile_options(p25_iq_replay PRIVATE -ffunction-sections -fdata-sections)
target_link_options(p25_iq_replay PRIVATE -Wl,--gc-sections)
add_executable(lr2021_p25_replay tools/lr2021_p25_replay.c ${APP}/p25/p25_lr_iq.c ${APP}/p25/p25_lr_frontend.c ${_p25_replay_sources})
target_link_libraries(lr2021_p25_replay ls_harness m)
target_include_directories(lr2021_p25_replay PRIVATE ${FW}/components/imbe_vocoder)
target_compile_options(lr2021_p25_replay PRIVATE -ffunction-sections -fdata-sections)
target_link_options(lr2021_p25_replay PRIVATE -Wl,--gc-sections)
add_test(NAME lr2021_p25_rate_bridge COMMAND lr2021_p25_replay selftest)
set_tests_properties(lr2021_p25_rate_bridge PROPERTIES TIMEOUT 30)
add_test(NAME lr2021_p25_frontend_benchmark COMMAND lr2021_p25_replay benchmark)
set_tests_properties(lr2021_p25_frontend_benchmark PROPERTIES TIMEOUT 60)
ls_add_test(test_p25_tsdu ${APP}/p25/dsd_frame.c ${APP}/p25/p25_tsbk.c
    ${APP}/p25/p25_ess.c ${APP}/p25/p25_lcw.c)
ls_add_test(test_p25_tsbk ${APP}/p25/p25_tsbk.c
    ${APP}/p25/grant_follower.c ${APP}/p25/p25_ess.c
    ${APP}/p25/p25_controls.c)
ls_add_test(test_p25_split ${APP}/p25/p25_split.c ${APP}/p25/p25_tsbk.c
    ${APP}/p25/scan_ctrl.c ${APP}/p25/grant_follower.c
    ${APP}/p25/p25_ess.c ${APP}/p25/p25_controls.c)
ls_add_test(test_p25_ess ${APP}/p25/p25_ess.c)
ls_add_test(test_p25_voice_hold ${APP}/p25/p25_voice_hold.c)
ls_add_test(test_p25_sync_confirm ${APP}/p25/p25_sync_confirm.c)
ls_add_test(test_p25_grant ${APP}/p25/p25_tsbk.c ${APP}/p25/grant_follower.c
    ${APP}/p25/p25_ess.c ${APP}/p25/p25_controls.c)
ls_add_test(test_p25_receive ${APP}/p25/dsd_frame.c ${APP}/p25/p25_tsbk.c
    ${APP}/p25/grant_follower.c ${APP}/p25/scan_ctrl.c
    ${APP}/p25/p25_ess.c ${APP}/p25/p25_lcw.c ${APP}/p25/p25_controls.c)
ls_add_test(test_p25_scan_ctrl ${APP}/p25/scan_ctrl.c
    ${APP}/p25/grant_follower.c ${APP}/p25/p25_ess.c
    ${APP}/p25/p25_controls.c)
ls_add_test(test_p25_geo ${APP}/p25/p25_geo.c)
ls_add_test(test_p25_route_example ${APP}/p25/p25_profile.c
    ${APP}/p25/p25_cqpsk_controls.c ${APP}/p25/p25_geo.c)
target_compile_definitions(test_p25_route_example PRIVATE
    P25_ROUTE_PROFILE_PATH="${FW}/tools/p25_profile_route.example")
ls_add_test(test_p25_profile ${APP}/p25/p25_profile.c
    ${APP}/p25/p25_cqpsk_controls.c)
target_compile_definitions(test_p25_profile PRIVATE
    P25_PROFILE_EXAMPLE_PATH="${FW}/tools/p25_profile.example")
ls_add_test(test_p25_program ${APP}/p25/p25_program.c ${APP}/p25/p25_profile.c ${APP}/p25/p25_geo.c
    ${APP}/p25/p25_cqpsk_controls.c
    ${APP}/p25/scan_ctrl.c ${APP}/p25/grant_follower.c
    ${APP}/p25/p25_controls.c ${APP}/p25/p25_ess.c)
ls_add_test(test_p25_scan_feedback
    ${FW}/components/lakeshark/core/scan_feedback.c
    ${APP}/p25/p25_tune_policy.c)
ls_add_test(test_p25_tg_roster ${APP}/p25/p25_tg_roster.c
    ${APP}/p25/scan_ctrl.c ${APP}/p25/grant_follower.c
    ${APP}/p25/p25_controls.c ${APP}/p25/p25_ess.c)
ls_add_test(test_p25_controls ${APP}/p25/p25_controls.c
    ${APP}/p25/scan_ctrl.c ${APP}/p25/grant_follower.c
    ${APP}/p25/p25_ess.c)
ls_add_test(test_p25_spectrum
    ${APP}/p25/p25_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c)
ls_add_test(test_fm_spectrum
    ${APP}/fm/fm_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c)
ls_add_test(test_p25_health ${APP}/p25/p25_health.c)
ls_add_test(test_p25_diag_disabled ${APP}/p25/diag.c)
target_compile_definitions(test_p25_diag_disabled PRIVATE
    diag_init=p25_diag_test_init
    diag_line=p25_diag_test_line
    diag_vline=p25_diag_test_vline
    diag_emit_periodic=p25_diag_test_emit_periodic
    diag_count_sync_attempt=p25_diag_test_count_sync_attempt
    diag_count_bch_result=p25_diag_test_count_bch_result
    diag_count_frame=p25_diag_test_count_frame
    diag_dump_nid=p25_diag_test_dump_nid
    diag_uptime_s=p25_diag_test_uptime_s)
target_link_options(test_p25_diag_disabled PRIVATE
    -Wl,--wrap=malloc
    -Wl,--wrap=calloc
    -Wl,--wrap=free)
ls_add_test(test_p25_lcw ${APP}/p25/p25_lcw.c)
ls_add_test(test_app_contract ${FW}/components/apps/tui/ls_app_docs.c)
ls_add_test(test_music_transport)
add_library(music_decode_host STATIC
    ${FW}/components/chmorgan__esp-audio-player/codecs/ls_decode.c
    ${FW}/components/chmorgan__esp-audio-player/codecs/ls_decode_codecs.c
    ${FW}/components/chmorgan__esp-audio-player/audio_wav.cpp)
target_include_directories(music_decode_host PUBLIC
    ${FW}/components/chmorgan__esp-audio-player/codecs shims)
target_link_libraries(music_decode_host PUBLIC m)
add_executable(test_music_decode tests/test_music_decode.c)
target_link_libraries(test_music_decode music_decode_host)
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/music_worker.inc
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/music_worker_extract.py
    ${FW}/components/chmorgan__esp-audio-player/audio_player.cpp ${CMAKE_CURRENT_BINARY_DIR}/music_worker.inc
    DEPENDS ${FW}/components/chmorgan__esp-audio-player/audio_player.cpp tests/music_worker_extract.py)
add_executable(test_music_player tests/test_music_player.cpp ${CMAKE_CURRENT_BINARY_DIR}/music_worker.inc)
target_include_directories(test_music_player PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${FW}/components/chmorgan__esp-audio-player)
target_link_libraries(test_music_player music_decode_host)
add_test(NAME test_music_player COMMAND test_music_player ${CMAKE_CURRENT_BINARY_DIR}/music-fixtures)
set_tests_properties(test_music_player PROPERTIES FIXTURES_REQUIRED music_audio)
add_executable(test_music_marks tests/test_music_marks.c ${FW}/components/apps/tui/ls_music_marks.c)
target_include_directories(test_music_marks PRIVATE ${FW}/components/apps/tui)
add_test(NAME test_music_marks COMMAND test_music_marks ${CMAKE_CURRENT_BINARY_DIR}/music-fixtures)
set_tests_properties(test_music_marks PROPERTIES FIXTURES_REQUIRED music_audio)
add_test(NAME music_fixtures COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/music_fixtures.py ${CMAKE_CURRENT_BINARY_DIR}/music-fixtures)
set_tests_properties(music_fixtures PROPERTIES FIXTURES_SETUP music_audio)
add_test(NAME test_music_decode COMMAND test_music_decode ${CMAKE_CURRENT_BINARY_DIR}/music-fixtures)
set_tests_properties(test_music_decode PROPERTIES FIXTURES_REQUIRED music_audio)
add_executable(test_music_decode_wav tests/test_music_decode.c
    ${FW}/components/chmorgan__esp-audio-player/codecs/ls_decode.c
    ${FW}/components/chmorgan__esp-audio-player/audio_wav.cpp)
target_include_directories(test_music_decode_wav PRIVATE
    ${FW}/components/chmorgan__esp-audio-player/codecs shims)
target_compile_definitions(test_music_decode_wav PRIVATE LS_AUDIO_COMPRESSED=0)
target_link_libraries(test_music_decode_wav PRIVATE m)
add_test(NAME test_music_decode_wav COMMAND test_music_decode_wav
    ${CMAKE_CURRENT_BINARY_DIR}/music-fixtures)
set_tests_properties(test_music_decode_wav PROPERTIES FIXTURES_REQUIRED music_audio)
ls_add_test(test_pixel_wf
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/ls_tui.c ${FW}/components/apps/tui/ls_font_cyr.c
    ${FW}/components/apps/tui/ls_tui_inset.c
    ${FW}/components/apps/tui/ls_font_list.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_14.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_pixel_wf PRIVATE
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
ls_add_test(test_wf_trace
    ${FW}/components/apps/tui/ls_waterfall.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/ls_tui.c ${FW}/components/apps/tui/ls_font_cyr.c
    ${FW}/components/apps/tui/ls_tui_inset.c ${FW}/components/apps/tui/ls_font_list.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_14.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/ls_touch_held_none.c)
target_include_directories(test_wf_trace PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_tray_present
    ${FW}/components/apps/tui/ls_tui.c ${FW}/components/apps/tui/ls_font_cyr.c
    ${FW}/components/apps/tui/ls_tui_inset.c
    ${FW}/components/apps/tui/ls_font_list.c
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_14.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_tray_present PRIVATE
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark/board
    ${FW}/bench/shims)
ls_add_test(test_music_spectro)
target_include_directories(test_music_spectro PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_music_backend ${FW}/components/apps/tui/ls_music_backend.c
    ${FW}/components/apps/tui/ls_music_marks.c
    ${FW}/components/apps/tui/ls_audio_analysis.c
    ${FW}/components/apps/tui/ls_audio_overview.c
    ${FW}/components/apps/tui/ls_audio_tools.c ${APP}/fm/aprs.c ${APP}/fm/fm_tone.c
    ${FW}/components/lakeshark/audio/call_store.c
    ${FW}/components/lakeshark/audio/call_recorder.c
    ${FW}/components/lakeshark/audio/call_archive.c)
target_include_directories(test_music_backend BEFORE PRIVATE
    ${FW}/components/chmorgan__esp-audio-player/include
    ${CMAKE_CURRENT_SOURCE_DIR}/shims/music
    ${FW}/components/apps/tui ${FW}/components/lakeshark)
target_link_options(test_music_backend PRIVATE -Wl,--wrap=fopen -Wl,--wrap=fclose -Wl,--wrap=fseek -Wl,--wrap=fwrite -Wl,--wrap=fflush -Wl,--wrap=audio_player_get_state)
target_link_libraries(test_music_backend music_decode_host)
ls_add_test(test_wav_decoder ${FW}/components/chmorgan__esp-audio-player/audio_wav.cpp)
target_include_directories(test_wav_decoder PRIVATE ${FW}/components/chmorgan__esp-audio-player)
target_include_directories(test_music_transport PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_tui_music
    ${FW}/components/apps/tui/ls_audio_view.c
    ${FW}/components/apps/tui/ls_audio_layers.c
    ${FW}/components/apps/tui/ls_music_options.c
    ${FW}/components/apps/tui/ls_picker.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    ${FW}/components/apps/tui/screens/ext/scr_music.c
    ${FW}/components/apps/tui/ls_level.c
    ${FW}/components/apps/tui/ls_volume.c
    ${FW}/components/apps/tui/ls_deskframe.c
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_tui_music PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
# ls_picker.c follows a dragging finger; these suites have none.
foreach(no_touch test_tui_picker test_radio_select test_options test_scan_shell test_tui_music)
    target_sources(${no_touch} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/shims/ls_touch_none.c
        ${CMAKE_CURRENT_SOURCE_DIR}/shims/put_glass_plain.c)
endforeach()
target_link_libraries(test_tui_music music_decode_host)
target_compile_definitions(test_tui_music PRIVATE LS_MUSIC_FIXTURES="${CMAKE_CURRENT_BINARY_DIR}/music-fixtures")
set_tests_properties(test_tui_music PROPERTIES FIXTURES_REQUIRED music_audio)
add_custom_target(music_tests DEPENDS test_music_backend test_music_spectro
    test_music_transport test_tui_music test_music_decode test_music_player test_music_marks)
add_executable(test_music_analysis tests/test_music_analysis.c ${FW}/components/apps/tui/ls_audio_analysis.c)
target_include_directories(test_music_analysis PRIVATE ${FW}/components/apps/tui)
target_compile_options(test_music_analysis PRIVATE -O2)
target_link_libraries(test_music_analysis m)
add_test(NAME test_music_analysis COMMAND test_music_analysis)
add_dependencies(music_tests test_music_analysis)
add_executable(test_music_overview tests/test_music_overview.c
    ${FW}/components/apps/tui/ls_audio_overview.c ${FW}/components/apps/tui/ls_audio_analysis.c)
target_include_directories(test_music_overview PRIVATE ${FW}/components/apps/tui)
target_compile_options(test_music_overview PRIVATE -O2)
target_link_libraries(test_music_overview music_decode_host)
add_test(NAME test_music_overview COMMAND test_music_overview ${CMAKE_CURRENT_BINARY_DIR}/music-fixtures)
set_tests_properties(test_music_overview PROPERTIES FIXTURES_REQUIRED music_audio)
add_dependencies(music_tests test_music_overview)
add_executable(test_music_tools tests/test_music_tools.c ${FW}/components/apps/tui/ls_audio_tools.c
    ${FW}/components/apps/tui/ls_audio_analysis.c ${APP}/fm/aprs.c ${APP}/fm/fm_tone.c)
target_include_directories(test_music_tools PRIVATE ${FW}/components/apps/tui ${APP}/fm)
target_compile_options(test_music_tools PRIVATE -O2)
target_link_libraries(test_music_tools m)
add_test(NAME test_music_tools COMMAND test_music_tools)
add_dependencies(music_tests test_music_tools)
target_include_directories(test_app_contract PRIVATE
    ${FW}/components/apps/tui)

# LAKE TV's picture-timed sound against a model player (tv_sync.inc).
ls_add_test(test_tv_sync)
target_include_directories(test_tv_sync PRIVATE ${FW}/components/lakeshark/board)
ls_add_test(test_tv_room)
target_include_directories(test_tv_room PRIVATE ${FW}/components/lakeshark/board)
ls_add_test(test_tv_music)
target_include_directories(test_tv_music PRIVATE ${FW}/components/lakeshark/board)

# LAKE TV's screen logic: OPTIONS packing, lineup numbers, the GUIDE span.
ls_add_test(test_tv_logic)
target_include_directories(test_tv_logic PRIVATE
    ${FW}/components/apps/tui/screens/ext ${FW}/components/lakeshark/board)

# Links the real loader, so it does not take the hardware stubs.
ls_add_test(test_userapp
    ${FW}/components/apps/tui/ls_userapp.c
    ${FW}/components/apps/tui/ls_app.c)
target_include_directories(test_userapp PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_dmr
    ${APP}/dmr/dmr_sync.c
    ${APP}/dmr/dmr_slot.c
    ${APP}/dmr/dmr_bptc.c
    ${APP}/dmr/dmr_lc.c
    ${APP}/dmr/dmr_burst.c)
ls_add_test(test_dmr_framer
    ${APP}/dmr/dmr_sync.c
    ${APP}/dmr/dmr_slot.c
    ${APP}/dmr/dmr_bptc.c
    ${APP}/dmr/dmr_lc.c
    ${APP}/dmr/dmr_burst.c
    ${APP}/dmr/dmr_framer.c)
ls_add_test(test_dmr_watch ${DMR_WATCH_SRCS})
ls_add_test(test_dmr_voice ${DMR_WATCH_VOICE_SRCS}
    fixtures/dmr_gen.c fixtures/nxdn_ambe_fx.cpp)
target_include_directories(test_dmr_voice PRIVATE ${P2}/upstream)
target_link_libraries(test_dmr_voice p25_phase2_host)
set_target_properties(test_dmr_voice PROPERTIES LINKER_LANGUAGE CXX)
# DMR calls through dmr_app into the call archive, writer pumped per burst.
ls_add_test(test_dmr_record ${DMR_WATCH_VOICE_SRCS} ${APP}/dmr/dmr_app.c
    ${FW}/components/lakeshark/audio/call_archive.c ${FW}/components/lakeshark/audio/call_recorder.c
    ${FW}/components/lakeshark/audio/call_store.c
    fixtures/dmr_gen.c fixtures/nxdn_ambe_fx.cpp)
target_compile_definitions(test_dmr_record PRIVATE CALL_ARCHIVE_HOST_TEST=1)
target_include_directories(test_dmr_record PRIVATE ${P2}/upstream)
target_link_libraries(test_dmr_record p25_phase2_host)
set_target_properties(test_dmr_record PROPERTIES LINKER_LANGUAGE CXX)
ls_add_test(test_mhz_hz)
target_include_directories(test_mhz_hz PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_dmr_fec ${DMR_CORE_SRCS})
ls_add_test(test_dmr_calls ${DMR_WATCH_SRCS})
ls_add_test(test_subghz_nrz ${APP}/subghz/subghz_nrz.c)
ls_add_test(test_subghz_card)
ls_add_test(test_subghz_remote ${APP}/subghz/subghz_remote.c)
target_include_directories(test_subghz_remote PRIVATE ${APP}/subghz)
ls_add_test(test_subghz_keys ${FW}/components/apps/tui/subghz_keys.c
    ${APP}/subghz/subghz_file.c ${APP}/subghz/subghz_pwm.c ${FW}/app-sdk/lib/lap_press.c)
target_include_directories(test_subghz_keys PRIVATE ${APP}/subghz ${FW}/components/apps/tui ${FW}/app-sdk/lib)
ls_add_test(test_subghz_lib ${FW}/components/apps/tui/subghz_lib.c ${FW}/components/apps/tui/subghz_keys.c
    ${APP}/subghz/subghz_file.c)
target_include_directories(test_subghz_lib PRIVATE ${APP}/subghz ${FW}/components/apps/tui)
ls_add_test(test_subghz_import ${FW}/components/apps/tui/subghz_import.c
    ${FW}/components/apps/tui/subghz_lib.c ${FW}/components/apps/tui/subghz_keys.c
    ${APP}/subghz/subghz_file.c vendor/miniz/miniz_tinfl.c)
target_include_directories(test_subghz_import PRIVATE vendor/miniz ${APP}/subghz ${FW}/components/apps/tui)
ls_add_test(test_subghz_file ${APP}/subghz/subghz_file.c)
target_include_directories(test_subghz_file PRIVATE ${APP}/subghz)
target_compile_definitions(test_subghz_file PRIVATE
    CC1101_FSK_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/cc1101-fsk-ch2-t99.sub")
target_include_directories(test_subghz_nrz PRIVATE ${APP}/subghz)
ls_add_test(test_tx_unlocked ${APP}/subghz/subghz_file.c
    ${FW}/components/lakeshark/radio/tx_policy.c)
target_include_directories(test_tx_unlocked PRIVATE ${APP}/subghz
    ${FW}/components/apps/tui ${FW}/components/meshcore)
target_compile_definitions(test_tx_unlocked PRIVATE LS_TX_UNLOCKED=1)
ls_add_test(test_subghz_pwm
    ${APP}/subghz/subghz_pwm.c
    ${APP}/rec/rec_ook24.c)
target_include_directories(test_subghz_pwm PRIVATE
    ${APP}/subghz ${APP}/rec)
set(DMR_IQ_SRCS
    ${DMR_WATCH_SRCS}
    ${APP}/p25/dsp_pipeline.c
    ${APP}/p25/dsd_filters.c
    ${APP}/p25/p25_cqpsk_controls.c
    ${APP}/p25/p25_demod_control.c
    fixtures/dmr_iq_gen.c)
ls_add_test(test_dmr_over_iq ${DMR_IQ_SRCS})
target_include_directories(test_dmr_over_iq PRIVATE ${APP}/dmr ${APP}/p25)
ls_add_test(test_dmr_sweep ${DMR_IQ_SRCS})
target_include_directories(test_dmr_sweep PRIVATE ${APP}/dmr ${APP}/p25)
# The test keeps the codewords itself, in the vocoder's place.
set(DMR_RX_FIX_SRCS ${DMR_IQ_SRCS} fixtures/dmr_gen.c)
list(REMOVE_ITEM DMR_RX_FIX_SRCS ${FW}/bench/shims/dmr_voice_none.c)
ls_add_test(test_dmr_rx_fix ${DMR_RX_FIX_SRCS})
target_include_directories(test_dmr_rx_fix PRIVATE ${APP}/dmr ${APP}/p25)
set(NXDN_SRCS ${APP}/nxdn/nxdn_fec.c ${APP}/nxdn/nxdn_l3.c ${APP}/nxdn/nxdn_rx.c)
ls_add_test(test_nxdn_fec ${NXDN_SRCS} fixtures/nxdn_gen.c)
target_include_directories(test_nxdn_fec PRIVATE ${APP}/nxdn)
ls_add_test(test_nxdn_over_iq ${NXDN_SRCS}
    ${APP}/nxdn/nxdn_watch.c ${APP}/nxdn/nxdn_symsync.c ${APP}/nxdn/nxdn_voice.c ${APP}/nxdn/nxdn_vcw.c
    ${FW}/components/lakeshark/audio/ambe_vcw.c
    ${APP}/p25/dsp_pipeline.c ${APP}/p25/dsd_filters.c
    ${APP}/p25/p25_cqpsk_controls.c ${APP}/p25/p25_demod_control.c
    fixtures/nxdn_gen.c fixtures/nxdn_ambe_fx.cpp)
target_include_directories(test_nxdn_over_iq PRIVATE ${APP}/nxdn ${APP}/dmr ${APP}/p25 ${P2}/upstream)
target_link_libraries(test_nxdn_over_iq p25_phase2_host)
set_target_properties(test_nxdn_over_iq PROPERTIES LINKER_LANGUAGE CXX)
ls_add_test(test_wifi_sta ${FW}/main/ls_wifi_sta_core.c)
ls_add_test(test_ble_hci_rx_guard ${FW}/main/ble_hci_rx_guard.c
    shims/hci_rx_fake.c)
target_link_options(test_ble_hci_rx_guard PRIVATE -Wl,--wrap=hci_rx_handler
    -Wl,--wrap=transport_drv_reconfigure)
ls_add_test(test_wifi_operation)
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_compass_quality_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_compass_quality_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_ble_explorer_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ble_explorer_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_trial_apps_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_trial_apps_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_lab_apps_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_lab_apps_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_net_apps_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_net_apps_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_pad_mesh_apps_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_pad_mesh_apps_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_tap_dice_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tap_dice_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_iridium_pinball_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_iridium_pinball_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_drones_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_drones_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_drones_sky_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_drones_sky_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_drones_wifi_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_drones_wifi_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_drones_video_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_drones_video_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_tv_aim_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tv_aim_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_wardrive_place_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wardrive_place_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_diag_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_diag_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_experiments_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_experiments_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_falls_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_falls_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_falls_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_falls_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_wf_apps_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wf_apps_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_receiver_keys COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_receiver_keys.py" "$<TARGET_FILE:lssim>" "${LSSIM_SWIPE}")
    foreach(app IN ITEMS adsb map fm)
        add_test(NAME test_tray_paths_recorded_${app} COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tray_paths.py" "$<TARGET_FILE:lssim>" --recorded ${app})
    endforeach()
    add_test(NAME test_tft_page_top COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tft_page_top.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_back_routes COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_back_routes.py" "$<TARGET_FILE:lssim>")
    if(NOT LSSIM_SWIPE)
        add_test(NAME test_rf_panel COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rf_panel.py" "$<TARGET_FILE:lssim>")
        add_test(NAME test_falls_square_ui COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_falls_qol_ui.py" "$<TARGET_FILE:lssim>" square)
    endif()
    add_test(NAME test_fm_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fm_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_home_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_home_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_meshtastic_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_meshtastic_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_labs_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_labs_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_zigbee_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_zigbee_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_dect_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_dect_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_link_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_link_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_map_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_mesh_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mesh_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_bridge_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bridge_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_mixrf_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mixrf_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_music_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_music_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_routines_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_routines_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_notes_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_notes_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_p25_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_p25_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_radios_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_radios_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_rec_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rec_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_set_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_set_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_level_gap COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_level_gap.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_slider_hold COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_slider_hold.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_square_radio_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_square_radio_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_subghz_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_subghz_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_sweep_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_sweep_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_subghz_stack COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_subghz_stack.py" "${CMAKE_CURRENT_BINARY_DIR}")
    add_test(NAME test_party_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_party_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_locker_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_locker_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_terminal_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_terminal_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_tiles_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tiles_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_update_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_update_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_freqs_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_freqs_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_rfsurvey_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rfsurvey_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_fox_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fox_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_meters_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_meters_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_digi_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_digi_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_tmach_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tmach_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_board_bench COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_board_bench.py")
    add_test(NAME test_first_start COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_first_start.py" "$<TARGET_FILE:lssim>")
    # Every switch of view in FALLS, with a quick screen and with a slow one that sees rows half done.
    foreach(look 2 77)
        add_test(NAME test_falls_hops_${look} COMMAND lssim falls -o falls_hops.bmp)
        set_tests_properties(test_falls_hops_${look} PROPERTIES PASS_REGULAR_EXPRESSION "hops: ([0-9]+) of 56 good"
            FAIL_REGULAR_EXPRESSION "BAD" ENVIRONMENT "LSSIM_FALLS_HOPS=1;LSSIM_LR_FALLS=1;LSSIM_LORA=lr2021;LSSIM_HOP_MS=${look}")
    endforeach()
    add_test(NAME test_store_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_store_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_packs_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_packs_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_bootlog_qol_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bootlog_qol_ui.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_files_menu_fit COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_files_menu_fit.py")
    add_test(NAME test_module_check COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_module_check.py")
    add_test(NAME test_mod_exports COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mod_exports.py")
    add_test(NAME test_compass_accuracy_io COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_compass_accuracy_io.py")
    add_test(NAME test_flash_polling COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_flash_polling.py")
endif()
ls_add_test(test_wifi_file_stream)
ls_add_test(test_ls_sweep ${FW}/components/lakeshark/dsp/ls_sweep_core.c)
target_include_directories(test_ls_sweep PRIVATE ${FW}/components/lakeshark/dsp)
ls_add_test(test_ls_search_core ${FW}/components/lakeshark/dsp/ls_search_core.c ${FW}/components/lakeshark/dsp/ls_sweep_core.c)
target_include_directories(test_ls_search_core PRIVATE ${FW}/components/lakeshark/dsp)
ls_add_test(test_cell_core ${APP}/cell/cell_core.c ${FW}/components/lakeshark/dsp/ls_sweep_core.c)
target_include_directories(test_cell_core PRIVATE ${APP}/cell ${FW}/components/lakeshark/dsp)
ls_add_test(test_cell_scan ${APP}/cell/cell_core.c)
target_include_directories(test_cell_scan PRIVATE ${APP}/cell)
ls_add_test(test_cell_region ${APP}/cell/cell_core.c ${APP}/cell/cell_book.c)
target_include_directories(test_cell_region PRIVATE ${APP}/cell ${FW}/components/lakeshark)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_cell_review COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cell_review.py")
    # cell_preview.py relinks this build's lssim objects; it defaults to bench/build.
    set_tests_properties(test_cell_review PROPERTIES ENVIRONMENT "LS_CELL_BUILD=${CMAKE_CURRENT_BINARY_DIR}")
    add_test(NAME test_cell_worker COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cell_worker.py")
endif()
ls_add_test(test_cell_sweep ${FW}/components/lakeshark/dsp/ls_sweep.c ${FW}/components/lakeshark/dsp/ls_sweep_core.c)
target_include_directories(test_cell_sweep PRIVATE ${FW}/components/lakeshark/dsp ${FW}/components/lakeshark/radio)
ls_add_test(test_cell_monitor ${APP}/cell/cell_core.c ${FW}/components/lakeshark/dsp/ls_sweep_core.c)
target_include_directories(test_cell_monitor PRIVATE ${APP}/cell ${FW}/components/lakeshark/core ${FW}/components/lakeshark/dsp ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/board)
# Cells from recordings, where the folder is there: the cases that need it are left out without it.
function(ls_cell_recordings t)
    if(EXISTS ${FW}/integrations/cell-recordings/expected.h)
        target_include_directories(${t} PRIVATE ${FW}/integrations/cell-recordings)
        target_compile_definitions(${t} PRIVATE LS_CELL_RECORDINGS="${FW}/integrations/cell-recordings")
    endif()
endfunction()
# The LR2021 as CELL's receiver: recordings through its filter, and the lease.
ls_add_test(test_cell_lr ${APP}/cell/lte_upsample.c ${APP}/cell/cell_core.c ${APP}/cell/lte_fft.c ${APP}/cell/cell_look.c ${APP}/cell/lte_crs.c
    ${APP}/cell/lte_sync.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_code.c ${APP}/cell/lte_sib1.c ${APP}/cell/lte_resample.c)
target_include_directories(test_cell_lr PRIVATE ${APP}/cell ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/board ${FW}/components/lakeshark/core ${FW}/components/lakeshark)
ls_cell_recordings(test_cell_lr)
ls_add_test(test_cell_report ${APP}/cell/cell_report_core.c)
target_include_directories(test_cell_report PRIVATE ${APP}/cell)
ls_add_test(test_lte_fft ${APP}/cell/lte_fft.c)
target_include_directories(test_lte_fft PRIVATE ${APP}/cell)
ls_add_test(test_lte_sync ${APP}/cell/lte_fft.c ${APP}/cell/lte_sync.c)
target_include_directories(test_lte_sync PRIVATE ${APP}/cell)
ls_add_test(test_lte_resample ${APP}/cell/lte_resample.c)
target_include_directories(test_lte_resample PRIVATE ${APP}/cell)
ls_add_test(test_lte_code ${APP}/cell/lte_code.c)
target_include_directories(test_lte_code PRIVATE ${APP}/cell)
ls_add_test(test_lte_mib ${APP}/cell/lte_fft.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_code.c)
target_include_directories(test_lte_mib PRIVATE ${APP}/cell)
ls_add_test(test_lte_sib1 ${APP}/cell/lte_fft.c ${APP}/cell/lte_sib1.c ${APP}/cell/lte_code.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_sync.c ${APP}/cell/lte_resample.c)
target_include_directories(test_lte_sib1 PRIVATE ${APP}/cell)
ls_cell_recordings(test_lte_sib1)
ls_add_test(test_lte_cells ${APP}/cell/lte_fft.c)
target_include_directories(test_lte_cells PRIVATE ${APP}/cell)
ls_add_test(test_nr_ssb ${APP}/cell/lte_fft.c)
target_include_directories(test_nr_ssb PRIVATE ${APP}/cell)
ls_add_test(test_lte_looks ${APP}/cell/lap_lte.c ${APP}/cell/lte_resample.c ${APP}/cell/lte_looks.c ${APP}/cell/lte_fft.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_code.c)
target_include_directories(test_lte_looks PRIVATE ${APP}/cell)
ls_add_test(test_lte_crs ${APP}/cell/lte_fft.c ${APP}/cell/lte_code.c)
target_include_directories(test_lte_crs PRIVATE ${APP}/cell)
# Names for cells whose message was not read.
ls_add_test(test_cell_who ${FW}/components/apps/tui/screens/ext/cell_who.c ${APP}/cell/cell_book.c ${APP}/cell/cell_core.c)
target_include_directories(test_cell_who PRIVATE ${APP}/cell ${FW}/components/lakeshark ${FW}/components/apps/tui/screens/ext)
# Since the last visit, and where bearings put a tower.
ls_add_test(test_cell_here ${FW}/components/apps/tui/screens/ext/cell_here.c ${APP}/cell/cell_book.c ${APP}/cell/cell_core.c ${FW}/app-sdk/lib/lap_visits.c ${FW}/app-sdk/lib/lap_cross.c)
target_include_directories(test_cell_here PRIVATE ${APP}/cell ${FW}/components/lakeshark ${FW}/components/lakeshark/dsp ${FW}/components/apps/tui/screens/ext)
ls_add_test(test_cell_paper ${FW}/components/apps/tui/screens/ext/cell_paper.c ${FW}/components/apps/tui/screens/ext/cell_here.c ${APP}/cell/cell_book.c ${APP}/cell/cell_core.c ${FW}/app-sdk/lib/lap_visits.c ${FW}/app-sdk/lib/lap_cross.c)
target_include_directories(test_cell_paper PRIVATE ${APP}/cell ${FW}/components/lakeshark ${FW}/components/lakeshark/dsp ${FW}/components/apps/tui/screens/ext)
ls_add_test(test_cell_book ${APP}/cell/cell_book.c)
target_include_directories(test_cell_book PRIVATE ${APP}/cell ${FW}/components/lakeshark)
ls_add_test(test_cell_walk ${APP}/cell/cell_walk.c ${APP}/cell/cell_core.c)
target_include_directories(test_cell_walk PRIVATE ${APP}/cell)
if(EXISTS ${FW}/integrations/cell-recordings/expected.h)
ls_add_test(test_cell_look ${APP}/cell/lte_fft.c ${APP}/cell/cell_look.c ${APP}/cell/lte_crs.c ${APP}/cell/lte_sync.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_code.c ${APP}/cell/lte_sib1.c ${APP}/cell/lte_resample.c)
target_include_directories(test_cell_look PRIVATE ${APP}/cell)
ls_cell_recordings(test_cell_look)
else()
    ls_left_out(test_cell_look "no cell recordings (integrations/cell-recordings)")
endif()
ls_add_test(test_lte_sync_full ${APP}/cell/lte_fft.c ${APP}/cell/lte_sync.c)
target_include_directories(test_lte_sync_full PRIVATE ${APP}/cell)
target_compile_definitions(test_lte_sync_full PRIVATE LTE_SYNC_SEARCH_SAMPLES=57600)
if(EXISTS ${FW}/integrations/cell-recordings/expected.h)
ls_add_test(test_lte_find ${APP}/cell/lte_fft.c ${APP}/cell/lte_crs.c ${APP}/cell/lte_sync.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_code.c ${APP}/cell/lte_sib1.c ${APP}/cell/lte_resample.c)
target_include_directories(test_lte_find PRIVATE ${APP}/cell)
ls_cell_recordings(test_lte_find)
else()
    ls_left_out(test_lte_find "no cell recordings (integrations/cell-recordings)")
endif()
ls_add_test(test_ble_link ${FW}/main/ble_link_core.c)
target_include_directories(test_ble_link PRIVATE ${FW}/main)
ls_add_test(test_flipper_telemetry_contract
    ${FW}/main/flipper_link_telemetry.c
    ${APP}/fm/fm_mode_label.c
    ${FW}/main/ble_link_core.c)
target_include_directories(test_flipper_telemetry_contract PRIVATE ${FW}/main)
target_include_directories(test_flipper_telemetry_contract PRIVATE
    ${FW}/components/lakeshark)
ls_add_test(test_ls_time)
ls_add_test(test_ls_reset)
target_include_directories(test_ls_reset BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests/errlog_shims)
ls_add_test(test_ls_cpu_busy ${FW}/components/lakeshark/core/ls_cpu_busy.c)
ls_add_test(test_ls_flash_task
    ${FW}/components/lakeshark/core/ls_flash_task.c
    ${FW}/components/lakeshark/core/ls_nvs_safe.c
    ${FW}/main/ble_link_host_task.c)
target_include_directories(test_ls_flash_task PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_app_registry_lifecycle
    ${FW}/components/lakeshark/core/app_registry.c)
target_include_directories(test_app_registry_lifecycle PRIVATE
    ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark/radio)
ls_add_test(test_p25_entry_settings
    ${APP}/p25/p25_entry_settings.c
    ${APP}/p25/p25_cqpsk_controls.c
    ${FW}/components/lakeshark/core/ls_flash_task.c
    ${FW}/components/lakeshark/core/ls_nvs_safe.c)
target_include_directories(test_p25_entry_settings PRIVATE
    ${FW}/components/lakeshark/core)
ls_add_test(test_media_playlist
    ${FW}/components/apps/tui/media_playlist.c)
ls_add_test(test_radio_endpoint
    ${FW}/components/lakeshark/radio/radio_endpoint.c)
ls_add_test(test_c6_wf ${FW}/components/apps/tui/ls_c6_wf.c)
target_include_directories(test_c6_wf PRIVATE ${FW}/components/apps/tui)
# The worker with real threads: the test plays the C6 and the tasks.
ls_add_test(test_c6_run ${FW}/components/apps/tui/ls_c6_wf.c)
target_include_directories(test_c6_run PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_rtl_wf ${FW}/components/apps/tui/ls_rtl_wf.c)
target_include_directories(test_rtl_wf PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_rtl_run ${FW}/components/apps/tui/ls_rtl_wf.c)
target_include_directories(test_rtl_run PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_falls_range ${FW}/components/apps/tui/ls_falls_range.c)
target_include_directories(test_falls_range PRIVATE ${FW}/components/apps/tui)
# The Wi-Fi coprocessor's looks: the real driver and the coprocessor's own
# session code around a made-up radio, link and clock (c6_sdr_sim.h).
ls_add_test(test_c6_sdr
    ${FW}/components/lakeshark/radio/c6_client.c
    ${FW}/components/lakeshark/radio/radio_endpoint.c
    ${FW}/components/lakeshark/radio/c6_sdr.c
    ${FW}/c6_firmware/sdr/ls_c6sdr.c)
target_include_directories(test_c6_sdr PRIVATE ${FW}/c6_firmware/sdr)
ls_add_test(test_cell_c6
    ${FW}/components/lakeshark/radio/radio_endpoint.c
    ${FW}/components/lakeshark/radio/c6_sdr.c
    ${FW}/c6_firmware/sdr/ls_c6sdr.c
    ${APP}/cell/cell_c6.c ${APP}/cell/nr_ssb.c ${APP}/cell/lte_looks.c
    ${APP}/cell/lte_fft.c ${APP}/cell/lte_sib1.c ${APP}/cell/lte_code.c
    ${APP}/cell/lte_sync.c ${APP}/cell/lte_mib.c ${APP}/cell/lte_resample.c)
target_include_directories(test_cell_c6 PRIVATE ${APP}/cell ${FW}/c6_firmware/sdr
    ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/core)
ls_cell_recordings(test_cell_c6)
ls_add_test(test_c6_inspect ${FW}/c6_setup/main/c6_inspect.c)
target_compile_definitions(test_c6_inspect PRIVATE LS_C6_FIRMWARE_DIR="${FW}/c6_firmware")
ls_add_test(test_hackrf_radio
    ${FW}/components/lakeshark/radio/hackrf_radio.c)
ls_add_test(test_hackrf_decim
    ${FW}/components/lakeshark/radio/hackrf_radio.c)
ls_add_test(test_usb_chan_guard)
target_include_directories(test_usb_chan_guard PRIVATE ${FW}/components/lakeshark/radio)
ls_add_test(test_usb_descriptors)
target_include_directories(test_usb_descriptors PRIVATE ${FW}/components/lakeshark/board)
ls_add_test(test_imu_pose_policy)
target_include_directories(test_imu_pose_policy PRIVATE ${FW}/components/lakeshark/board)
ls_add_test(test_imu_status_policy)
target_include_directories(test_imu_status_policy PRIVATE ${FW}/components/lakeshark/board)
ls_add_test(test_radio_health
    ${FW}/components/lakeshark/radio/radio_endpoint.c
    ${FW}/components/lakeshark/radio/radio_health.c)
ls_add_test(test_radio_health_report
    ${FW}/components/lakeshark/radio/radio_endpoint.c
    ${FW}/components/lakeshark/radio/radio_health.c)
# a dongle that enumerates and then answers no control request. The
# endpoint counts control io, the watchdog escalates without waiting for a
# stall that cannot come, and the root-port cycle keeps the order IDF 5.4.3
# needs if it is not to abort.
ls_add_test(test_radio_control_fault
    ${FW}/components/lakeshark/radio/radio_endpoint.c
    ${FW}/components/lakeshark/radio/radio_health.c)
ls_add_test(test_radio_ppm
    ${FW}/components/lakeshark/radio/radio_endpoint.c
    ${FW}/components/lakeshark/radio/radio_health.c)
# SDR front ends (bias-T, PPM by dongle, AGC/amp/stages) through the registry.
ls_add_test(test_radio_frontend
    ${FW}/components/lakeshark/radio/radio_frontend.c
    ${FW}/components/lakeshark/radio/radio_endpoint.c)
# RF LAB readings on synthetic I/Q.
ls_add_test(test_rflab ${FW}/app-sdk/apps/rflab/rflab_meas.c)
target_include_directories(test_rflab PRIVATE ${FW}/app-sdk/apps/rflab)
# Two of its runs against each other: antenna, filter, amplifier, nothing.
ls_add_test(test_rflab_cmp ${FW}/app-sdk/apps/rflab/rflab_cmp.c ${FW}/app-sdk/apps/rflab/rflab_meas.c
    ${FW}/app-sdk/lib/lap_ab.c)
target_include_directories(test_rflab_cmp PRIVATE ${FW}/app-sdk/apps/rflab ${FW}/app-sdk/lib)
ls_add_test(test_usb_port_cycle
    ${FW}/components/lakeshark/radio/usb_port_cycle.c)
# USB Ethernet adapters (CDC-ECM, RNDIS): descriptors from real adapters,
# routing beside the SDR dongles, notifications and the frame path.
ls_add_test(test_usb_net
    ${FW}/components/lakeshark/radio/usb_net_desc.c)
# boot recovery cycles the port for a device that is attached and silent,
# and leaves an empty port alone.
ls_add_test(test_usb_boot_retry
    ${FW}/components/lakeshark/radio/usb_boot_retry.c)
# FM's radio open bounded for io, lifted by an endpoint change.
ls_add_test(test_radio_open_retry
    ${FW}/components/lakeshark/radio/radio_open_retry.c)
ls_add_test(test_usb_stream_start
    ${FW}/components/lakeshark/radio/esp_libusb.c)
target_link_options(test_usb_stream_start PRIVATE
    -Wl,--wrap=calloc -Wl,--wrap=free -Wl,--wrap=xSemaphoreCreateBinary
    -Wl,--wrap=xSemaphoreCreateMutex -Wl,--wrap=vSemaphoreDelete)
ls_add_test(test_receiver_diagnostics
    ${FW}/components/lakeshark/radio/receiver_diagnostics.c)
ls_add_test(test_iq_control_preemption ${FW}/components/lakeshark/radio/iq_app_control.c)
target_include_directories(test_iq_control_preemption BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shims/iq_critical)
ls_add_test(test_iq_app_control
    ${FW}/components/lakeshark/radio/iq_app_control.c
    ${FW}/components/lakeshark/radio/radio_endpoint.c)
target_include_directories(test_media_playlist PRIVATE ${FW}/components/apps/tui)
target_compile_definitions(test_media_playlist PRIVATE
    CONFIG_AUDIO_PLAYER_ENABLE_MP3=1
    CONFIG_AUDIO_PLAYER_ENABLE_WAV=1)
ls_add_test(test_player_state
    ${FW}/components/bsp_extra/src/bsp_extra_player_state.c)


ls_add_test(test_player_open
    ${FW}/components/bsp_extra/src/bsp_extra_player_open.c
    ${FW}/components/bsp_extra/src/bsp_extra_player_state.c
    ${FW}/managed_components/chmorgan__esp-file-iterator/file_iterator.c)
target_compile_options(test_player_open PRIVATE -Wno-format)
target_link_options(test_player_open PRIVATE
    -Wl,--wrap=fopen
    -Wl,--wrap=fclose)


ls_add_test(test_media_supported
    ${FW}/components/apps/tui/media_playlist.c)
target_include_directories(test_media_supported PRIVATE ${FW}/components/apps/tui)
target_compile_definitions(test_media_supported PRIVATE
    CONFIG_AUDIO_PLAYER_ENABLE_MP3=1
    CONFIG_AUDIO_PLAYER_ENABLE_WAV=1)








ls_add_test(test_usb_autoreboot_pref
    ${FW}/components/lakeshark/core/usb_autoreboot_pref.c)
target_include_directories(test_usb_autoreboot_pref PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_p25_ldu2_ess ${APP}/p25/p25p1_ldu2.c ${APP}/p25/p25_ess.c)
ls_add_test(test_p25_os4_decode ${APP}/p25/p25_os4_decode.c ${APP}/p25/p25_os4_lut.c
    ${APP}/p25/p25_os4_nn.c ${APP}/p25/p25_os4_nn_model.c)
ls_add_test(test_p25_hdu_ess ${APP}/p25/p25p1_hdu.c
    ${APP}/p25/p25p1_ldu.c ${APP}/p25/p25_ess.c)
ls_add_test(test_location_pref)
ls_add_test(test_p25_tg_observed ${APP}/p25/p25_tg_observed.c ${APP}/p25/p25_lcw.c)
file(GLOB P25_IMBE_TEST_SOURCES ${FW}/components/imbe_vocoder/*.cc)
# The vocoder overflows on purpose and is correct doing it.  L_add in
# basicop2.cc is the ETSI saturating add: it performs the addition that
# overflows and then reads the sign bits to clamp to MIN_32/MAX_32, which is
# how every fixed-point reference implementation of that operator is written.
# v_synt.cc says so on the line itself - "integer multiplication by mod 1".
#
# So the wrap is the contract, and -fwrapv states it instead of leaving it to
# chance.  It also keeps UBSan out of code whose whole method it would
# otherwise report, which is what left the sanitizer gate red and unrunnable:
# two of its three failures were this, and neither was a defect.
set_source_files_properties(
    ${P25_IMBE_TEST_SOURCES} ${FW}/components/imbe_vocoder/imbe_shim.cpp
    PROPERTIES COMPILE_OPTIONS "-fwrapv")
add_executable(test_imbe_pcm tests/test_imbe_pcm.cpp ${P25_IMBE_TEST_SOURCES}
    ${FW}/components/imbe_vocoder/imbe_shim.cpp)
target_include_directories(test_imbe_pcm PRIVATE ${FW}/components/imbe_vocoder)
target_link_libraries(test_imbe_pcm ls_harness m)
add_test(NAME test_imbe_pcm COMMAND test_imbe_pcm)
add_executable(test_imbe_alloc tests/test_imbe_alloc.cpp ${P25_IMBE_TEST_SOURCES}
    ${FW}/components/imbe_vocoder/imbe_shim.cpp)
target_include_directories(test_imbe_alloc PRIVATE ${FW}/components/imbe_vocoder)
target_link_libraries(test_imbe_alloc ls_harness m)
add_test(NAME test_imbe_alloc COMMAND test_imbe_alloc)

ls_add_test(test_ls_crash
    ${FW}/components/lakeshark/core/ls_crash.c)
target_include_directories(test_ls_crash PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_ls_errlog
    ${FW}/components/lakeshark/core/ls_errlog.c)
target_include_directories(test_ls_errlog PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_ls_bootlog
    ${FW}/components/lakeshark/core/ls_bootlog.c)
target_include_directories(test_ls_bootlog PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_ls_term
    ${FW}/components/apps/tui/ls_term_scroll.c)
target_include_directories(test_ls_term PRIVATE
    ${FW}/components/apps/tui)

ls_add_test(test_ls_term_runner ${FW}/components/apps/tui/ls_term_scroll.c)
target_include_directories(test_ls_term_runner BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/term_shims
    ${FW}/components/apps/tui)

ls_add_test(test_ls_errlog_esp
    ${FW}/components/lakeshark/core/ls_errlog.c
    ${FW}/components/lakeshark/core/ls_errlog_esp.c)
target_include_directories(test_ls_errlog_esp BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/errlog_shims
    ${FW}/components/lakeshark/core)

# The same cases with the log in Log V2's three pieces (the T-Display).
add_executable(test_ls_errlog_esp_v2 tests/test_ls_errlog_esp.c
    ${FW}/components/lakeshark/core/ls_errlog.c
    ${FW}/components/lakeshark/core/ls_errlog_esp.c)
target_link_libraries(test_ls_errlog_esp_v2 ls_harness m)
add_test(NAME test_ls_errlog_esp_v2 COMMAND test_ls_errlog_esp_v2)
target_include_directories(test_ls_errlog_esp_v2 BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/errlog_shims
    ${FW}/components/lakeshark/core)
target_compile_definitions(test_ls_errlog_esp_v2 PRIVATE CONFIG_LOG_VERSION_2=1)

ls_add_test(test_ls_crash_esp
    ${FW}/components/lakeshark/core/ls_crash.c
    ${FW}/components/lakeshark/core/ls_crash_esp.c)
target_include_directories(test_ls_crash_esp BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/crash_shims
    ${FW}/components/lakeshark/core)
target_compile_definitions(test_ls_crash_esp PRIVATE CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=1)

ls_add_test(test_ui_language
    ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/tuilib/tui_core.c
    ${FW}/components/apps/tui/ls_font_cyr.c
    ${FW}/components/apps/tui/ls_font_mono_14.c
    ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_24.c
    ${FW}/components/lakeshark/core/settings_schema.c)
target_include_directories(test_ui_language PRIVATE
    ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib
    ${FW}/components/lakeshark/core
    ${FW}/bench/shims)

ls_add_test(test_ls_err_name ${FW}/components/lakeshark/core/ls_err_name.c)
target_include_directories(test_ls_err_name PRIVATE ${FW}/components/lakeshark/core)
ls_add_test(test_settings_schema
    ${FW}/components/lakeshark/core/settings_schema.c)
target_include_directories(test_settings_schema PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_p25_demod_pref_cache
    ${FW}/components/lakeshark/core/p25_demod_pref_cache.c)
target_include_directories(test_p25_demod_pref_cache PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_nfc_ndef
    ${FW}/components/lakeshark/nfc/ndef.c)
target_include_directories(test_nfc_ndef PRIVATE
    ${FW}/components/lakeshark/nfc)

ls_add_test(test_nfc_t2t
    ${FW}/components/lakeshark/nfc/t2t.c)
target_include_directories(test_nfc_t2t PRIVATE
    ${FW}/components/lakeshark/nfc)

ls_add_test(test_nfc_a
    ${FW}/components/lakeshark/nfc/nfc_a.c)
target_include_directories(test_nfc_a PRIVATE
    ${FW}/components/lakeshark/nfc)

ls_add_test(test_ls_version
    ${FW}/components/lakeshark/core/ls_version.c)
target_include_directories(test_ls_version PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_safe_mode
    ${FW}/components/lakeshark/core/ls_safe_mode.c)
target_include_directories(test_safe_mode PRIVATE
    ${FW}/components/lakeshark/core)

ls_add_test(test_tui_contrast
    ${FW}/components/apps/tui/ls_theme.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c)
target_include_directories(test_tui_contrast PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_fm_tone ${APP}/fm/fm_tone.c)
ls_add_test(test_fm_am ${APP}/fm/fm_dsp.c)
add_executable(test_fm_rds_recovery tests/test_fm_rds_recovery.c
    ${FW}/components/lakeshark/dsp/wfm_mpx.c ${FW}/components/lakeshark/dsp/rds.c)
target_include_directories(test_fm_rds_recovery PRIVATE ${FW}/app-sdk/include
    ${FW}/app-sdk/lib ${FW}/components/lakeshark/dsp)
target_compile_options(test_fm_rds_recovery PRIVATE -UNDEBUG)
target_link_libraries(test_fm_rds_recovery m)
add_test(NAME test_fm_rds_recovery COMMAND test_fm_rds_recovery)
ls_add_test(test_wfm_rds ${APP}/fm/fm_dsp.c ${FW}/components/lakeshark/dsp/wfm_mpx.c
    ${FW}/components/lakeshark/dsp/rds.c)
# A diagnostic, like p25_iq_replay: an FM-rate IQ capture through NFM and POCSAG.
add_executable(fm_iq_replay tools/fm_iq_replay.c ${APP}/fm/pocsag.c ${APP}/fm/fm_dsp.c)
target_link_libraries(fm_iq_replay ls_harness m)

ls_add_test(test_field shims/pocsag_rest_fake.c
    ${FW}/components/lakeshark/rx/ls_rx_head.c ${FW}/components/lakeshark/rx/rx_pocsag.c
    ${FW}/components/lakeshark/core/ls_decoded.c
    ${FW}/components/apps/tui/ls_field.c ${FW}/components/apps/tui/ls_compass.c ${FW}/components/apps/tui/ls_compass_learn.c ${FW}/components/apps/tui/ls_notes.c)
ls_add_test(test_labs_limits)
target_include_directories(test_labs_limits PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${FW}/components/lakeshark/radio ${FW}/components/meshcore)
ls_add_test(test_labs_numbers)
target_include_directories(test_labs_numbers PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${FW}/components/meshcore)
# Only the numpad callback is linked; the screen's drawing dependencies are unused.
target_compile_options(test_labs_numbers PRIVATE -fwhole-program -ffunction-sections -fdata-sections)
target_link_options(test_labs_numbers PRIVATE -Wl,--gc-sections)
target_include_directories(test_field PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
ls_add_test(test_wmm ${FW}/components/apps/tui/ls_wmm.c)
target_include_directories(test_wmm PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_compass_art ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_compass_art PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_compass_live ${FW}/components/apps/tui/ls_compass_live.c ${FW}/components/apps/tui/ls_compass.c ${FW}/components/apps/tui/ls_wmm.c tests/stubs_compass_live.c)
target_include_directories(test_compass_live PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
ls_add_test(test_compass_learn ${FW}/components/apps/tui/ls_compass_learn.c ${FW}/components/apps/tui/ls_compass.c)
ls_add_test(test_compass_accuracy ${FW}/components/apps/tui/ls_compass_live.c
    ${FW}/components/apps/tui/ls_compass.c ${FW}/components/apps/tui/ls_compass_learn.c
    ${FW}/components/apps/tui/ls_wmm.c tests/stubs_compass_live.c)
target_include_directories(test_compass_accuracy PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
target_compile_definitions(test_compass_accuracy PRIVATE COMPASS_TRACE="${FW}/bench/tests/data/compass_trace_lr.txt")
target_include_directories(test_compass_learn PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
ls_add_test(test_df ${FW}/components/apps/tui/ls_df.c ${FW}/components/apps/tui/ls_compass_live.c ${FW}/components/apps/tui/ls_compass.c ${FW}/components/apps/tui/ls_wmm.c tests/stubs_compass_live.c)
target_include_directories(test_df PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
# The shared bearing map: FOX HUNT, DRONES FIND and lap_bearing_* (BUGHUNT).
ls_add_test(test_bearing ${FW}/components/apps/tui/ls_bearing.c ${FW}/components/apps/tui/ls_df.c ${FW}/components/apps/tui/ls_df_fit.c)
target_include_directories(test_bearing PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
target_compile_definitions(test_bearing PRIVATE COMPASS_TRACE="${FW}/bench/tests/data/compass_trace_lr.txt")
# AIM's way, its +- and the word "sure" over thousands of made-up turns (ls_aim.c is inside the test).
ls_add_test(test_ls_aim ${FW}/components/apps/tui/ls_bearing.c ${FW}/components/apps/tui/ls_df.c ${FW}/components/apps/tui/ls_df_fit.c ${FW}/components/apps/tui/tuilib/tui_core.c)
target_include_directories(test_ls_aim PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
ls_add_test(test_ble_heard ${FW}/components/apps/tui/ls_ble_heard.c)
target_include_directories(test_ble_heard PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_sun ${FW}/components/apps/tui/ls_sun.c)
target_include_directories(test_sun PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_textbuf ${FW}/app-sdk/lib/ls_textbuf.c)
ls_add_test(test_notes ${FW}/components/apps/tui/ls_notes.c)
target_include_directories(test_notes PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
target_compile_definitions(test_notes PRIVATE LS_NOTES_TEST=1)
ls_add_test(test_lssim_notes)
add_dependencies(test_lssim_notes lssim)
target_compile_definitions(test_lssim_notes PRIVATE LSSIM_EXE="$<TARGET_FILE:lssim>")
ls_add_test(test_note_blocks ${FW}/components/apps/tui/ls_note_blocks.c ${FW}/components/apps/tui/ls_notes.c ${FW}/components/apps/tui/ls_value.c)
target_include_directories(test_note_blocks PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
target_compile_definitions(test_note_blocks PRIVATE LS_NOTES_TEST=1)
target_include_directories(test_textbuf PRIVATE ${LS_TUI_APP_INCLUDES})
ls_add_test(test_compass ${FW}/components/apps/tui/ls_compass.c)
target_include_directories(test_compass PRIVATE ${LS_TUI_APP_INCLUDES})
target_compile_definitions(test_field PRIVATE LS_FIELD_TEST=1)

ls_add_test(test_carto_block_cache)
target_include_directories(test_carto_block_cache PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_map_view)
target_include_directories(test_map_view PRIVATE ${FW}/components/lakeshark)

ls_add_test(test_map_motion ${FW}/components/apps/tui/ls_map_motion.c)
target_include_directories(test_map_motion PRIVATE ${LS_TUI_APP_INCLUDES})

ls_add_test(test_adsb_follow ${FW}/components/apps/tui/ls_follow.c)
target_include_directories(test_adsb_follow PRIVATE ${FW}/components/apps/tui)

ls_add_test(test_map_marks
    ${FW}/components/apps/tui/mapkit/mk_log.c ${FW}/components/apps/tui/mapkit/mk_fence.c
    ${FW}/components/apps/tui/ls_map_marks.c
    ${FW}/components/apps/tui/ls_geo.c)
target_include_directories(test_map_marks PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/apps/tui ${FW}/bench/shims)
target_include_directories(test_tui_screens PRIVATE ${CARTO}/include)

ls_add_test(test_nfc_classic ${FW}/components/lakeshark/nfc/nfc_classic.c)

add_executable(test_p25_phase2 tests/test_p25_phase2.cpp)
target_link_libraries(test_p25_phase2 p25_phase2_host ls_harness m)
add_test(NAME test_p25_phase2 COMMAND test_p25_phase2)
ls_add_test(test_p25_phase2_dsp ${APP}/p25/dsp_pipeline.c ${APP}/p25/p25_cqpsk_controls.c fixtures/lsm_gen.c)
target_compile_definitions(test_p25_phase2_dsp PRIVATE LSM_GEN_BAUD=6000)
# Phase II symbols through the LR2021's 125 kHz IQ16 and p25_lr_frontend.
ls_add_test(test_p25_phase2_lr ${APP}/p25/dsp_pipeline.c ${APP}/p25/p25_cqpsk_controls.c
            ${APP}/p25/p25_lr_frontend.c fixtures/lsm_gen.c)
target_compile_definitions(test_p25_phase2_lr PRIVATE LSM_GEN_BAUD=6000)
# DOPPLER RADAR: carrier search, tracking and Doppler rows from LR IQ16.
ls_add_test(test_radar_dsp ${FW}/components/apps/tui/experiments/radar_dsp.c)
target_include_directories(test_radar_dsp PRIVATE ${FW}/components/apps/tui/experiments)

foreach(target test_tui_picker test_radio_select test_options test_tui_wireless test_tui_waterfall_claim
               test_tui_waterfall_scale test_tui_quick test_tui_waterfall_stall
               test_tui_keyboard test_scan_shell)
    target_compile_definitions(${target} PRIVATE LS_TUI_CORNER_STUB=1)
endforeach()
foreach(target test_tui_picker test_radio_select test_options test_tui_quick test_tui_keyboard
               test_scan_shell)
    target_compile_definitions(${target} PRIVATE LS_TUI_WIDE_STUB=1)
endforeach()
target_include_directories(test_nfc_classic PRIVATE ${FW}/components/lakeshark/nfc)

ls_add_test(test_scan_engine
    ${FW}/components/lakeshark/core/scan_feedback.c
    ${FW}/components/lakeshark/core/scan_geo.c)
ls_add_test(test_scan_geo ${FW}/components/lakeshark/core/scan_geo.c
    ${FW}/components/lakeshark/core/scan_import.c)
ls_add_test(test_scan_sd_store)
ls_add_test(test_scan_journal ${FW}/components/lakeshark/core/scan_journal_codec.c)
target_include_directories(test_scan_journal PRIVATE ${FW}/components/lakeshark/core)
ls_add_test(test_scan_store)
target_include_directories(test_scan_store BEFORE PRIVATE ${FW}/bench/shims/scan_store)
ls_add_test(test_scan_upload ${FW}/components/lakeshark/core/scan_import.c)
# FREQS: the bank format, the importers, the filters and the store on a card.
ls_add_test(test_freqs
    ${FW}/components/apps/tui/ls_freqs.c
    ${FW}/components/lakeshark/core/scan_import.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_freqs PRIVATE ${FW}/bench/shims ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib ${FW}/components/lakeshark/core)
# FREQS on the desk: its table orders, fields, bank moves and undo, and the desk widgets.
ls_add_test(test_freqs_desk
    ${FW}/components/apps/tui/ls_freqs.c
    ${FW}/components/apps/tui/ls_freqs_desk.c
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/lakeshark/core/scan_import.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_freqs_desk PRIVATE ${FW}/bench/shims ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib ${FW}/components/lakeshark/core)
ls_add_test(test_freqs_learned
    ${FW}/components/apps/tui/ls_freqs_learned.c
    ${FW}/components/apps/tui/ls_freqs.c
    ${FW}/components/lakeshark/core/ls_chandb.c
    ${FW}/components/lakeshark/core/scan_import.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
target_include_directories(test_freqs_learned PRIVATE ${FW}/bench/shims ${FW}/components/apps/tui
    ${FW}/components/apps/tui/tuilib ${FW}/components/lakeshark/core)
target_link_libraries(test_freqs_learned Threads::Threads)
ls_add_test(test_scan_list_route
    ${FW}/components/lakeshark/core/scan_import.c
    ${FW}/components/lakeshark/core/scan_geo.c)
target_compile_definitions(test_scan_list_route PRIVATE
    SCAN_LIST_ROUTE_PATH="${FW}/tools/scanlist_route.lscan")
ls_add_test(test_hub_transfer)

# Fault injection: the HTTP server, the card and the heap misbehave on request.
function(ls_add_fault_test name)
    add_executable(${name} tests/${name}.c tests/fault_shims/ls_fault_shims.c ${ARGN})
    target_link_libraries(${name} ls_harness m)
    target_include_directories(${name} BEFORE PRIVATE tests/fault_shims)
    target_include_directories(${name} PRIVATE ${FW}/main ${FW}/components/ls_textpack/include ${FW}/components/apps ${FW}/components/apps/tui)
    target_compile_definitions(${name} PRIVATE
        xTaskCreatePinnedToCoreWithCaps=lf_t_create xTaskNotifyGive=lf_t_give
        ulTaskNotifyTake=lf_t_take vTaskDelay=lf_t_delay
        heap_caps_get_free_size=lf_heap_free_size)
    add_test(NAME ${name} COMMAND ${name})
endfunction()
function(ls_fault_unit_flags)
    set_source_files_properties(${ARGN} PROPERTIES COMPILE_OPTIONS "-include;${FW}/bench/tests/fault_shims/ls_fault_fs.h")
endfunction()
ls_add_fault_test(test_fault_fetch ${FW}/main/ls_fetch.c)
ls_fault_unit_flags(${FW}/main/ls_fetch.c)
ls_add_fault_test(test_fault_packs ${FW}/main/ls_fetch.c)
ls_fault_unit_flags(${FW}/bench/tests/test_fault_packs.c)
target_include_directories(test_fault_packs PRIVATE ${FW}/components/lakeshark)
target_compile_definitions(test_fault_packs PRIVATE ULS_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/uls_fixture.lsul")
# The same cases over ls_packs.c as it was before LANG catalog rows (the last
# such commit), so a catalog with LANG rows is known to leave those builds alone.
execute_process(COMMAND git -C ${FW} show ba4bd79c7:main/ls_packs.c
    OUTPUT_FILE ${CMAKE_CURRENT_BINARY_DIR}/ls_packs_before_lang.c RESULT_VARIABLE LS_PACKS_OLD_RC ERROR_QUIET)
if(LS_PACKS_OLD_RC EQUAL 0)
    add_executable(test_fault_packs_old tests/test_fault_packs.c tests/fault_shims/ls_fault_shims.c ${FW}/main/ls_fetch.c)
    target_link_libraries(test_fault_packs_old ls_harness m)
    target_include_directories(test_fault_packs_old BEFORE PRIVATE tests/fault_shims)
    target_include_directories(test_fault_packs_old PRIVATE ${FW}/main ${FW}/components/ls_textpack/include ${FW}/components/apps ${FW}/components/apps/tui)
    target_compile_definitions(test_fault_packs_old PRIVATE
        xTaskCreatePinnedToCoreWithCaps=lf_t_create xTaskNotifyGive=lf_t_give
        ulTaskNotifyTake=lf_t_take vTaskDelay=lf_t_delay
        heap_caps_get_free_size=lf_heap_free_size
        LS_PACKS_OLD_SRC="${CMAKE_CURRENT_BINARY_DIR}/ls_packs_before_lang.c"
        ULS_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/uls_fixture.lsul")
    add_test(NAME test_fault_packs_old COMMAND test_fault_packs_old)
else()
    ls_left_out(test_fault_packs_old "the commit before LANG packs is not in this checkout")
endif()
target_include_directories(test_scan_engine PRIVATE
    ${FW}/components/lakeshark
    ${FW}/components/lakeshark/radio
    ${APP}/p25 ${APP}/fm)

ls_add_test(test_cell_session ${APP}/cell/cell_session.c)
target_include_directories(test_cell_session PRIVATE ${APP}/cell)
ls_add_test(test_panel_id)
target_include_directories(test_panel_id PRIVATE ${FW}/components/lakeshark/board)
ls_add_test(test_touch_idle ${FW}/components/lakeshark/board/ls_touch.c)
target_compile_definitions(test_touch_idle PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
target_sources(lssim PRIVATE ${APP}/subghz/subghz_pwm.c ${APP}/subghz/subghz_nrz.c)
target_sources(test_tui_screens PRIVATE ${APP}/subghz/subghz_pwm.c ${APP}/subghz/subghz_nrz.c)
target_sources(test_tui_render_dump PRIVATE ${APP}/subghz/subghz_pwm.c ${APP}/subghz/subghz_nrz.c)
foreach(exp_host test_experiments test_exp_air test_exp_heard test_exp_lr433 test_tui_screens test_tui_render_dump)
    if(TARGET ${exp_host})
        target_sources(${exp_host} PRIVATE shims/exp_no_iq.c)
    endif()
endforeach()
foreach(exp_host test_experiments test_exp_air test_exp_heard test_exp_lr433)
    if(TARGET ${exp_host})
        target_sources(${exp_host} PRIVATE shims/exp_fitted.c)
    endif()
endforeach()
foreach(player_host test_tui_screens test_tui_render_dump lssim)
    target_sources(${player_host} PRIVATE ${APP}/rec/rec_lr_iq.c ${APP}/rec/rec_lr_ook.c ${APP}/rec/rec_sidecar.c)
endforeach()
# SUB-GHZ's library of .sub files. It writes an index beside them, so each test
# has a card of its own in the build directory and never the drive's /sdcard.
foreach(subghz_host test_tui_screens test_tui_render_dump lssim)
    target_sources(${subghz_host} PRIVATE ${FW}/components/apps/tui/subghz_keys.c ${FW}/components/apps/tui/subghz_lib.c
        ${FW}/components/apps/tui/subghz_import.c vendor/miniz/miniz_tinfl.c)
    target_include_directories(${subghz_host} PRIVATE vendor/miniz)
endforeach()
target_compile_definitions(test_tui_screens PRIVATE SUBGHZ_CARD="sg_card_screens")
target_compile_definitions(test_tui_render_dump PRIVATE SUBGHZ_CARD="sg_card_dump")
# DECT, Zigbee and the LoRa sniffer save their settings: not on the drive's card either.
foreach(saver_host test_tui_screens test_tui_render_dump)
    target_compile_definitions(${saver_host} PRIVATE LS_DECT_ROOT="sdcard/lakeshark" LS_ZB_ROOT="sdcard/lakeshark"
        LS_SNIFF_ROOT="sdcard/lakeshark")
endforeach()

add_executable(subdecode tools/subdecode.c ${APP}/subghz/subghz_pwm.c ${APP}/subghz/subghz_nrz.c)
target_include_directories(subdecode PRIVATE ${APP}/subghz)

# The production voice path end to end on a real capture: HDU/LDU/TDU, the ESS
# mute policy and the OP25 IMBE decoder. A diagnostic, like p25_iq_replay;
# test_p25_voice_capture turns it into a gate when a capture is present.
set(P25_VOICE_REPLAY_SOURCES
    ${APP}/p25/dsp_pipeline.c
    ${APP}/p25/dsd_symbol.c
    ${APP}/p25/dsd_dibit.c
    ${APP}/p25/dsd_frame_sync.c
    ${APP}/p25/dsd_frame.c
    ${APP}/p25/dsd_filters.c
    ${APP}/p25/dsd_main.c
    ${APP}/p25/p25p1_heuristics.c
    ${APP}/p25/p25p1_hdu.c
    ${APP}/p25/p25p1_ldu.c
    ${APP}/p25/p25p1_ldu1.c
    ${APP}/p25/p25p1_ldu2.c
    ${APP}/p25/p25p1_tdu.c
    ${APP}/p25/p25p1_tdulc.c
    ${APP}/p25/p25p1_check_nid.c
    ${APP}/p25/p25p1_check_hdu.cpp
    ${APP}/p25/p25p1_check_ldu.cpp
    ${APP}/p25/Hamming.cpp
    ${APP}/p25/p25_lcw.c
    ${APP}/p25/p25_ess.c
    ${APP}/p25/p25_tsbk.c
    ${APP}/p25/p25_cqpsk_controls.c
    ${APP}/p25/p25_acquisition.c
    ${APP}/p25/p25_voice_hold.c
    ${APP}/p25/p25_symbol_synth.c
    ${APP}/p25/imbe_chase.c
    ${FW}/components/mbelib/mbelib.c
    ${FW}/components/mbelib/ecc.c
    ${FW}/components/mbelib/imbe7200x4400.c
    ${P25_IMBE_TEST_SOURCES}
    ${FW}/components/imbe_vocoder/imbe_shim.cpp)
add_executable(p25_voice_replay tools/p25_voice_replay.c ${APP}/p25/p25_lr_frontend.c ${P25_VOICE_REPLAY_SOURCES})
ls_add_test(test_mbe_hamming ${FW}/components/mbelib/ecc.c)
ls_add_test(test_imbe_chase ${APP}/p25/imbe_chase.c ${FW}/components/mbelib/ecc.c)
# The Golay syndrome tables built at start-up equal the constants they replaced.
ls_add_test(test_golay_tables ${FW}/components/mbelib/ecc.c)
target_link_libraries(test_golay_tables p25_phase2_host)
target_include_directories(p25_voice_replay PRIVATE ${FW}/components/imbe_vocoder)
target_link_libraries(p25_voice_replay ls_harness m)
add_executable(test_star_rx tests/test_star_rx.c
    ${FW}/app-sdk/apps/walkie/star_rx.c ${FW}/app-sdk/apps/walkie/star_tx.c)
target_include_directories(test_star_rx PRIVATE ${FW}/app-sdk/apps/walkie)
target_link_libraries(test_star_rx m)
add_test(NAME test_star_rx COMMAND test_star_rx)
foreach(t IN ITEMS test_flrc_fsk test_lr_deviation_stream test_dmr_radio)
    add_executable(${t} tests/${t}.c)
    target_include_directories(${t} PRIVATE shims ${FW}/components/lakeshark/board)
    target_compile_options(${t} PRIVATE -UNDEBUG)
    add_test(NAME ${t} COMMAND ${t})
endforeach()

# A whole LONG call on the PC: speech, codec, modem, a noisy hopping channel.
set(STAR_LONG_DIR ${FW}/components/apps/modules/star_long)
file(GLOB STAR_LONG_SOFT ${STAR_LONG_DIR}/codec2/*.c)
list(REMOVE_ITEM STAR_LONG_SOFT ${STAR_LONG_DIR}/codec2/codec2.c)
list(APPEND STAR_LONG_SOFT ${STAR_LONG_DIR}/star_long_voice.c)
add_library(star_long_soft STATIC ${STAR_LONG_SOFT})
target_compile_options(star_long_soft PRIVATE -fsingle-precision-constant -include star_c2_env.h)
target_include_directories(star_long_soft PRIVATE ${STAR_LONG_DIR} ${STAR_LONG_DIR}/codec2)
add_executable(test_star_long walkie/long/test_star_long.c ${STAR_LONG_DIR}/star_long.c ${STAR_LONG_DIR}/star_long_work.c)
target_compile_options(test_star_long PRIVATE -O2 -UNDEBUG)
target_include_directories(test_star_long PRIVATE ${STAR_LONG_DIR} ${STAR_LONG_DIR}/codec2)
target_link_libraries(test_star_long star_long_soft m)
add_test(NAME test_star_long COMMAND test_star_long)

add_executable(test_lap_seal tests/test_lap_seal.c)
target_compile_options(test_lap_seal PRIVATE -O2 -UNDEBUG)
target_include_directories(test_lap_seal PRIVATE ${FW}/app-sdk/include)
add_test(NAME test_lap_seal COMMAND test_lap_seal)

add_executable(test_star_p25 walkie/test_star_p25.c
    ${FW}/components/apps/modules/star_p25.c ${P25_VOICE_REPLAY_SOURCES})
set(STAR_DMR_DIR ${FW}/components/apps/modules/star_dmr)
add_library(star_dmr_host STATIC
    ${STAR_DMR_DIR}/star_dmr.c ${STAR_DMR_DIR}/star_dmr_ambe.c
    ${STAR_DMR_DIR}/star_dmr_encoder.c ${STAR_DMR_DIR}/star_dmr_voice.c
    ${STAR_DMR_DIR}/star_dmr_pcm.c ${STAR_DMR_DIR}/star_dmr_stream.c
    ${FW}/components/lakeshark/audio/ambe_vcw.c ${DMR_CORE_SRCS})
target_include_directories(star_dmr_host PUBLIC ${STAR_DMR_DIR} ${FW}/app-sdk/include
    ${APP}/dmr ${FW}/components/lakeshark/audio)
target_link_libraries(star_dmr_host PUBLIC p25_phase2_host m)
target_link_libraries(test_dmr_radio PRIVATE star_dmr_host)
add_executable(test_dmr_pack walkie/dmr/test_dmr_pack.cpp)
target_compile_options(test_dmr_pack PRIVATE -UNDEBUG)
target_include_directories(test_dmr_pack PRIVATE ${P2}/upstream)
target_link_libraries(test_dmr_pack star_dmr_host)
add_test(NAME test_dmr_pack COMMAND test_dmr_pack)
foreach(name IN ITEMS star_dmr stream encoder scheduler)
    add_executable(test_dmr_${name} walkie/dmr/test_${name}.c fixtures/dmr_gen.c)
    target_compile_options(test_dmr_${name} PRIVATE -UNDEBUG)
    target_include_directories(test_dmr_${name} PRIVATE fixtures ${P2}/upstream)
    target_link_libraries(test_dmr_${name} star_dmr_host)
    add_test(NAME test_dmr_${name} COMMAND test_dmr_${name})
endforeach()
target_include_directories(test_dmr_scheduler PRIVATE shims ${FW}/components/lakeshark/board)
add_executable(test_dmr_stream_metadata tests/test_dmr_stream_metadata.c fixtures/dmr_gen.c)
target_compile_options(test_dmr_stream_metadata PRIVATE -UNDEBUG)
target_include_directories(test_dmr_stream_metadata PRIVATE fixtures)
target_link_libraries(test_dmr_stream_metadata star_dmr_host)
add_test(NAME test_dmr_stream_metadata COMMAND test_dmr_stream_metadata)
target_compile_definitions(test_star_p25 PRIVATE STAR_IMBE=1 STAR_DMR_RX=1)
target_include_directories(test_star_p25 PRIVATE ${FW}/components/imbe_vocoder ${FW}/app-sdk/include ${FW}/app-sdk/lib)
target_link_libraries(test_star_p25 ls_harness star_dmr_host m)
add_test(NAME test_star_p25 COMMAND test_star_p25)

# Generated voice calls through the production path, vocoder recorded:
# which IMBE frames reach the speaker, bit-exact, under the impairments that
# have broken voice on the air. The fixture includes the NID module itself,
# and the real vocoder is replaced by the recorder, so neither is linked.
set(P25_VOICE_CALL_SOURCES ${P25_VOICE_REPLAY_SOURCES})
list(REMOVE_ITEM P25_VOICE_CALL_SOURCES
    ${APP}/p25/p25p1_check_nid.c
    ${FW}/components/imbe_vocoder/imbe_shim.cpp
    ${P25_IMBE_TEST_SOURCES})
ls_add_test(test_p25_voice_call fixtures/p25_call_gen.c ${P25_VOICE_CALL_SOURCES})
target_include_directories(test_p25_voice_call PRIVATE
    ${FW}/components/imbe_vocoder ${CMAKE_CURRENT_SOURCE_DIR}/fixtures)

# Phase II from IQ: the public recording re-modulated at 6000 baud through
# dsp_pipeline, p25_p2_slice and the decoder. Needs LS_P25P2_CAPTURE, which
# bench/tools/check_p25p2_sample.py sets; passes with a note without it.
add_executable(test_p25_phase2_iq tests/test_p25_phase2_iq.c
    ${APP}/p25/dsp_pipeline.c ${APP}/p25/p25_cqpsk_controls.c
    ${APP}/p25/p25_p2_slice.c fixtures/lsm_gen.c)
target_compile_definitions(test_p25_phase2_iq PRIVATE LSM_GEN_BAUD=6000)
target_link_libraries(test_p25_phase2_iq p25_phase2_host ls_harness m)
add_test(NAME test_p25_phase2_iq COMMAND test_p25_phase2_iq)

# Phase II from a real call's 25 kS/s cs16 I/Q (GopherTrunk issue 1438),
# resampled to 240 kHz into the same path. Needs LS_P25P2_CS16_TS1 / _TS2;
# passes with a note without them.
add_executable(test_p25_phase2_cs16 tests/test_p25_phase2_cs16.c
    ${APP}/p25/dsp_pipeline.c ${APP}/p25/p25_cqpsk_controls.c
    ${APP}/p25/p25_p2_slice.c)
target_link_libraries(test_p25_phase2_cs16 p25_phase2_host ls_harness m)
add_test(NAME test_p25_phase2_cs16 COMMAND test_p25_phase2_cs16)

# Phase II follow policy; recording cases need LS_P25P2_CAPTURE.
add_executable(test_p25_p2_follow tests/test_p25_p2_follow.c
    ${APP}/p25/p25_p2_follow.c)
target_include_directories(test_p25_p2_follow PRIVATE ${APP}/p25)
target_link_libraries(test_p25_p2_follow p25_phase2_host ls_harness m)
add_test(NAME test_p25_p2_follow COMMAND test_p25_p2_follow)

ls_add_test(test_voice_up)
target_include_directories(test_voice_up PRIVATE ${FW}/components/lakeshark/audio)
ls_add_test(test_speech_level
    ${FW}/components/lakeshark/audio/speech_engine.cpp
    ${FW}/components/lakeshark/audio/audio_eq.c)
target_include_directories(test_speech_level PRIVATE
    ${FW}/components/lakeshark/audio ${FW}/components/lakeshark/core)
target_link_libraries(test_speech_level klatt_tts_host)

foreach(exp_id aviation uat)
    ls_add_test(test_exp_${exp_id}
        $<IF:$<STREQUAL:${exp_id},uat>,${APP}/adsb/uat_decode.c,${FW}/components/apps/tui/experiments/${exp_id}_decode.c>
        ${FW}/components/apps/tui/experiments/exp_${exp_id}.c
        ${FW}/components/apps/tui/ls_experiments.c)
    target_include_directories(test_exp_${exp_id} PRIVATE ${LS_TUI_APP_INCLUDES}
        ${FW}/components/apps/tui/experiments)
endforeach()

foreach(exp_id loramon zwave wisun)
    ls_add_test(test_exp_${exp_id} ${FW}/components/apps/tui/experiments/lorafam_decode.c
        ${FW}/components/apps/tui/experiments/exp_${exp_id}.c
        fixtures/lorafam_module_fake.c)
    target_include_directories(test_exp_${exp_id} PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/apps/tui/experiments)
endforeach()

target_sources(test_exp_zwave PRIVATE ${FW}/components/lakeshark/dsp/fsk_bits.c)
target_include_directories(test_exp_zwave PRIVATE ${FW}/components/lakeshark/dsp ${FW}/components/lakeshark/radio)
target_compile_definitions(test_exp_zwave PRIVATE LS_SX_IQ_HOST=1 LF_OWN_FITTED=1)

ls_add_test(test_same ${APP}/fm/same.c ${APP}/fm/same_store.c)

ls_add_test(test_same_notice ${APP}/fm/same.c ${APP}/fm/same_store.c)
target_include_directories(test_same_notice PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark)
target_compile_options(test_same_notice PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_same_notice PRIVATE -Wl,--gc-sections)

set_source_files_properties(tests/test_same_notice.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")

ls_add_test(test_aprs ${APP}/fm/aprs.c ${APP}/fm/aprs_store.c ${APP}/fm/fm_dsp.c)
ls_add_test(test_aprs_mode_action ${APP}/fm/fm_mode_label.c)
target_include_directories(test_aprs_mode_action PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${CARTO}/include)
target_compile_options(test_aprs_mode_action PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_aprs_mode_action PRIVATE -Wl,--gc-sections)
set_source_files_properties(tests/test_aprs_mode_action.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")
ls_add_test(test_call_recorder ${FW}/components/lakeshark/audio/call_recorder.c)
ls_add_test(test_call_store ${FW}/components/lakeshark/audio/call_recorder.c
    ${FW}/components/lakeshark/audio/call_store.c)
ls_add_test(test_call_archive ${FW}/components/lakeshark/audio/call_archive.c
    ${FW}/components/lakeshark/audio/call_recorder.c ${FW}/components/lakeshark/audio/call_store.c)
target_compile_definitions(test_call_archive PRIVATE CALL_ARCHIVE_HOST_TEST=1)
ls_add_test(test_call_archive_idle ${FW}/components/lakeshark/audio/call_archive.c
    ${FW}/components/lakeshark/audio/call_recorder.c ${FW}/components/lakeshark/audio/call_store.c)
target_compile_definitions(test_call_archive_idle PRIVATE CALL_ARCHIVE_HOST_TEST=1)

ls_add_test(test_wf_drag)
target_include_directories(test_wf_drag PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
target_compile_definitions(test_wf_drag PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_tui_calls ${FW}/components/apps/tui/ls_level.c ${FW}/components/apps/tui/ls_volume.c
    ${FW}/components/apps/tui/ls_calls.c ${FW}/components/apps/tui/ls_talk.c
    ${FW}/components/apps/tui/ls_square_list.c ${FW}/components/apps/tui/ls_geo.c ${FW}/components/apps/tui/ls_text.c
    ${FW}/components/apps/tui/ls_glyph.c
    ${FW}/components/apps/tui/ls_audio_view.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    tools/lssim_music.c
    ${FW}/components/apps/tui/ls_icons.c ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_motion.c ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/ls_tui.c ${FW}/components/apps/tui/ls_font_cyr.c ${FW}/components/apps/tui/ls_tui_inset.c
    ${FW}/components/apps/tui/ls_theme.c ${FW}/components/apps/tui/ls_font_list.c
    ${FW}/components/apps/tui/ls_font_mono_14.c ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_24.c)
target_include_directories(test_tui_calls PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
target_compile_definitions(test_tui_calls PRIVATE CALLS_RENDER_TEST=1 LS_CALLS_HOST_AUDIO=1 LSSIM_MUSIC_AUDIO=1)
ls_add_test(test_tui_p25_calls ${FW}/components/apps/tui/ls_calls.c ${FW}/components/apps/tui/ls_talk.c
    ${FW}/components/apps/tui/ls_square_list.c ${FW}/components/apps/tui/ls_geo.c ${FW}/components/apps/tui/ls_text.c
    ${FW}/components/apps/tui/ls_glyph.c
    ${FW}/components/apps/tui/screens/main/p25_calls_live.c ${APP}/p25/p25_tg_observed.c
    ${FW}/components/apps/tui/ls_audio_view.c
    ${FW}/components/apps/tui/ls_pixel_wf.c
    tools/lssim_music.c
    ${FW}/components/apps/tui/ls_icons.c ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_motion.c ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/ls_tui.c ${FW}/components/apps/tui/ls_font_cyr.c ${FW}/components/apps/tui/ls_tui_inset.c
    ${FW}/components/apps/tui/ls_theme.c ${FW}/components/apps/tui/ls_font_list.c
    ${FW}/components/apps/tui/ls_font_mono_14.c ${FW}/components/apps/tui/ls_font_mono_16.c
    ${FW}/components/apps/tui/ls_font_mono_24.c)
target_compile_definitions(test_tui_p25_calls PRIVATE LSSIM_MUSIC_AUDIO=1)
target_include_directories(test_tui_p25_calls PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${APP}/p25)
foreach(t test_tui_calls test_tui_p25_calls)     # the square list writes miles or km
    target_sources(${t} PRIVATE ${FW}/components/lakeshark/core/ls_tz.c)
endforeach()
ls_add_test(test_route ${FW}/components/lakeshark/core/ls_route.c)

ls_add_test(test_route_live
    ${FW}/components/apps/tui/ls_route_live.c
    ${FW}/components/lakeshark/core/ls_route.c)
target_include_directories(test_route_live PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)

target_link_options(test_route_live PRIVATE -Wl,--wrap=esp_timer_get_time)

foreach(route_ui_target test_tui_router test_tui_p25_screen test_tui_render_cost test_tui_render_dump)
    target_sources(${route_ui_target} PRIVATE shims/ls_route_hw_fake.c)
endforeach()
target_sources(test_tui_screens PRIVATE shims/ls_route_hw_fake.c)
target_sources(test_tui_screens PRIVATE shims/radios_holder_stub.c)   # FM / RF SURVEY / COMPASS busy-SDR keys
target_compile_definitions(test_tui_screens PRIVATE LS_ROUTE_FAKE_START_ONLY=1
    LS_FOX_DIR="${CMAKE_CURRENT_BINARY_DIR}/sim-sd/fox")

ls_add_test(test_lssim_route)
add_dependencies(test_lssim_route lssim)
target_compile_definitions(test_lssim_route PRIVATE
    LSSIM_EXE="$<TARGET_FILE:lssim>"
    ROUTE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/route.gpx"
    ROUTE_RENDER="${CMAKE_CURRENT_BINARY_DIR}/route-test.bmp")

foreach(merge_test test_map_layers test_notify_policy test_compass_storage)
    ls_add_test(${merge_test})
    target_include_directories(${merge_test} PRIVATE ${LS_TUI_APP_INCLUDES}
        ${FW}/components/lakeshark ${CARTO}/include)
    target_compile_options(${merge_test} PRIVATE -ffunction-sections -fdata-sections)
    target_link_options(${merge_test} PRIVATE -Wl,--gc-sections)
    set_source_files_properties(tests/${merge_test}.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")
endforeach()

target_sources(test_map_layers PRIVATE ${FW}/components/apps/tui/ls_geo.c ${FW}/components/apps/tui/ls_theme.c ${CARTO}/src/raster.c)

ls_add_test(test_ais ${APP}/fm/ais.c ${APP}/fm/ais_store.c ${APP}/fm/fm_mode_label.c)

ls_add_test(test_lssim_ais)
add_dependencies(test_lssim_ais lssim)
target_compile_definitions(test_lssim_ais PRIVATE
    LSSIM_EXE="$<TARGET_FILE:lssim>"
    AIS_RENDER="${CMAKE_CURRENT_BINARY_DIR}/ais-test.bmp")

ls_add_test(test_dmr_listen ${DMR_WATCH_SRCS})

target_sources(lssim PRIVATE fixtures/dmr_gen.c fixtures/nxdn_gen.c tools/lssim_nxdn.c)

ls_add_test(test_rs41 ${FW}/components/apps/tui/experiments/rs41_decode.c
    ${FW}/components/apps/tui/experiments/rs41_stream.c
    ${FW}/components/apps/tui/experiments/rs41_store.c)
target_include_directories(test_rs41 PRIVATE ${FW}/components/apps/tui/experiments)

target_sources(lssim PRIVATE tools/lssim_rs41.c tools/lssim_gps.c ${FW}/components/lakeshark/core/ls_track.c)

ls_add_test(test_fsk_bits ${FW}/components/lakeshark/dsp/fsk_bits.c)
target_include_directories(test_fsk_bits PRIVATE ${FW}/components/lakeshark/dsp)
ls_add_test(test_exp_rs41
    ${FW}/components/lakeshark/dsp/fsk_bits.c
    ${FW}/components/apps/tui/experiments/exp_rs41.c
    ${FW}/components/apps/tui/experiments/rs41_decode.c
    ${FW}/components/apps/tui/experiments/rs41_stream.c
    ${FW}/components/apps/tui/experiments/rs41_store.c
    ${FW}/components/apps/tui/ls_experiments.c)
target_include_directories(test_exp_rs41 PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark/dsp)

ls_add_test(test_lssim_rs41)
add_dependencies(test_lssim_rs41 lssim)
target_compile_definitions(test_lssim_rs41 PRIVATE
    LSSIM_EXE="$<TARGET_FILE:lssim>"
    RS41_RENDER="${CMAKE_CURRENT_BINARY_DIR}/rs41-test.bmp"
    RS41_ROUTE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/route.gpx")

# TILES uses its production screen with explicit transfer fixtures on the host.
target_sources(lssim PRIVATE ${FW}/components/apps/tui/screens/ext/scr_packs.c tools/lssim_tiles.c ${FW}/components/apps/tui/screens/ext/scr_tiles.c ${FW}/components/apps/tui/ls_place_search.c ${FW}/components/apps/tui/ls_globe.c)
target_compile_definitions(lssim PRIVATE LS_TILES_HOST=1)

# WARDRIVE's radio jobs: the scheduler and the decoders' sightings (wd_radio.c).
# WARDRIVE's GPS gate: weak fixes, settling, impossible jumps (wd_core.c).
add_executable(test_wd_gps tests/test_wd_gps.c ${FW}/components/apps/tui/wardrive/wd_core.c
    ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c ${FW}/components/apps/tui/wardrive/wd_track.c
    ${FW}/components/apps/tui/wardrive/wd_atlas.c ${FW}/components/apps/tui/wardrive/wd_replay.c)
target_include_directories(test_wd_gps PRIVATE "${FW}/components/apps/tui")
target_compile_options(test_wd_gps PRIVATE -UNDEBUG)
target_link_libraries(test_wd_gps PRIVATE m)
add_test(NAME test_wd_gps COMMAND test_wd_gps)
# WARDRIVE's START when only some of its memory is to be had (wd_begin).
add_executable(test_wd_begin tests/test_wd_begin.c ${FW}/components/apps/tui/wardrive/wd_core.c
    ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c ${FW}/components/apps/tui/wardrive/wd_track.c
    ${FW}/components/apps/tui/wardrive/wd_atlas.c ${FW}/components/apps/tui/wardrive/wd_replay.c)
target_include_directories(test_wd_begin PRIVATE "${FW}/components/apps/tui")
target_compile_options(test_wd_begin PRIVATE -UNDEBUG)
target_link_libraries(test_wd_begin PRIVATE m)
add_test(NAME test_wd_begin COMMAND test_wd_begin)
add_executable(test_wd_radio tests/test_wd_radio.c ${FW}/components/apps/tui/wardrive/wd_radio.c
    ${FW}/components/apps/tui/experiments/lr433_dec.c)
target_include_directories(test_wd_radio PRIVATE "${FW}/components/apps/tui")
target_link_libraries(test_wd_radio PRIVATE m)
add_test(NAME test_wd_radio COMMAND test_wd_radio)
# WARDRIVE's LTE cells, from a sighting to the card and back.
add_executable(test_wd_cells tests/test_wd_cells.c ${FW}/components/apps/tui/wardrive/wd_core.c
    ${FW}/components/apps/tui/wardrive/wd_radio.c ${FW}/components/apps/tui/experiments/lr433_dec.c
    ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c ${FW}/components/apps/tui/wardrive/wd_track.c
    ${FW}/components/apps/tui/wardrive/wd_atlas.c ${FW}/components/apps/tui/wardrive/wd_replay.c)
target_include_directories(test_wd_cells PRIVATE "${FW}/components/apps/tui")
target_compile_options(test_wd_cells PRIVATE -UNDEBUG)
target_link_libraries(test_wd_cells PRIVATE m)
add_test(NAME test_wd_cells COMMAND test_wd_cells)
# WARDRIVE HUNT: signatures and the tracker.
add_executable(test_wd_sig tests/test_wd_sig.c ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c ${FW}/components/apps/tui/wardrive/wd_core.c
    ${FW}/components/apps/tui/wardrive/wd_track.c ${FW}/components/apps/tui/wardrive/wd_atlas.c ${FW}/components/apps/tui/wardrive/wd_replay.c)
target_include_directories(test_wd_sig PRIVATE "${FW}/components/apps/tui")
target_compile_definitions(test_wd_sig PRIVATE WD_SIGS_TXT="${FW}/data/wardrive/sigs.txt")
target_link_libraries(test_wd_sig PRIVATE m)
add_test(NAME test_wd_sig COMMAND test_wd_sig)
add_executable(test_wd_track tests/test_wd_track.c ${FW}/components/apps/tui/wardrive/wd_track.c ${FW}/components/apps/tui/wardrive/wd_core.c
    ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c ${FW}/components/apps/tui/wardrive/wd_atlas.c ${FW}/components/apps/tui/wardrive/wd_replay.c)
target_include_directories(test_wd_track PRIVATE "${FW}/components/apps/tui")
target_link_libraries(test_wd_track PRIVATE m)
add_test(NAME test_wd_track COMMAND test_wd_track)

# Real CartoCore MAP renderer, pinned in-tree unless overridden for development.
set(CARTOCORE_DIR "$ENV{CARTOCORE_DIR}" CACHE PATH "CartoCore engine checkout for host MAP (defaults to vendored snapshot)")
if(NOT CARTOCORE_DIR)
    set(CARTOCORE_DIR "${FW}/components/cartocore/upstream")
endif()
if(CARTOCORE_DIR)
    set(CC_ROOT "${CARTOCORE_DIR}")
    include("${CC_ROOT}/components/cartocore/sources.cmake")
    if(NOT CC_EMBED_API_VERSION EQUAL 2 OR NOT CC_CTILE_FORMAT_MAX EQUAL 7)
        message(FATAL_ERROR "LakeShark CartoCore version mismatch: requires embedded API 2 and CTILE through v7")
    endif()
    add_library(cartocore_host STATIC ${CC_CORE_SRCS} ${CC_OUT_SRCS})
    target_include_directories(cartocore_host PUBLIC ${CC_PUBLIC_INCLUDE_DIRS})
    add_executable(test_wd_replay tests/test_wd_replay.c
        ${FW}/components/apps/tui/wardrive/wd_replay.c ${FW}/components/apps/tui/wardrive/wd_core.c
        ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c ${FW}/components/apps/tui/wardrive/wd_track.c ${FW}/components/apps/tui/wardrive/wd_atlas.c)
    target_include_directories(test_wd_replay PRIVATE "${FW}/components/apps/tui")
    target_link_libraries(test_wd_replay PRIVATE m)
    add_test(NAME test_wd_replay COMMAND test_wd_replay)
    add_executable(test_wd_atlas tests/test_wd_atlas.c
        ${FW}/components/apps/tui/wardrive/wd_atlas.c ${FW}/components/apps/tui/wardrive/wd_core.c
        ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c ${FW}/components/apps/tui/wardrive/wd_track.c ${FW}/components/apps/tui/wardrive/wd_replay.c)
    target_include_directories(test_wd_atlas PRIVATE "${FW}/components/apps/tui")
    target_link_libraries(test_wd_atlas PRIVATE m)
    add_test(NAME test_wd_atlas COMMAND test_wd_atlas)
    add_executable(test_carto_budget tests/test_carto_budget.c)
    target_include_directories(test_carto_budget PRIVATE "${FW}/components/apps/tui")
    add_test(NAME test_carto_budget COMMAND test_carto_budget)
    add_executable(test_cartocore_cells "${CC_ROOT}/tests/cells.c" "${CC_ROOT}/src/ingest/host_cellset.c")
    target_link_libraries(test_cartocore_cells cartocore_host m)
    target_compile_options(test_cartocore_cells PRIVATE -UNDEBUG)
    add_executable(test_cartocore_pan tests/test_carto_pan.c)
    target_link_libraries(test_cartocore_pan cartocore_host m)
    target_compile_options(test_cartocore_pan PRIVATE -UNDEBUG)
    add_test(NAME test_cartocore_pan COMMAND test_cartocore_pan "${FW}/data/sample_mini.ctile")
    set_tests_properties(test_cartocore_pan PROPERTIES WORKING_DIRECTORY "${FW}")
    add_executable(test_cartocore_decoded_cache "${CC_ROOT}/tests/decoded_cache.c")
    target_link_libraries(test_cartocore_decoded_cache cartocore_host m)
    add_test(NAME test_cartocore_decoded_cache COMMAND test_cartocore_decoded_cache "${FW}/data/sample_mini.ctile")
    file(READ "${FW}/data/sample_mini.ctile" CC_MINI_HEX HEX)
    string(REGEX REPLACE "(..)" "0x\\1," CC_MINI_BYTES "${CC_MINI_HEX}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/lssim_carto_mini.h" "static const uint8_t carto_mini[]={${CC_MINI_BYTES}};\n")
    set(CC_IDF "$ENV{IDF_PATH}")
    if(NOT CC_IDF)
        set(CC_IDF "C:/esp/v5.5.4/esp-idf")
    endif()
    set(CC_MBED "${CC_IDF}/components/mbedtls/mbedtls" CACHE PATH "Host SHA256 implementation")
    add_library(cells_sha STATIC "${CC_MBED}/library/sha256.c" "${CC_MBED}/library/platform_util.c" "${CC_MBED}/library/platform.c")
    target_include_directories(cells_sha PUBLIC "${CC_MBED}/include" "${CMAKE_CURRENT_SOURCE_DIR}/tools")
    target_compile_definitions(cells_sha PUBLIC MBEDTLS_CONFIG_FILE="cells_mbedtls_config.h")
    target_link_libraries(lssim cells_sha)
    target_sources(lssim PRIVATE ${FW}/components/apps/tui/ls_cartocore.c
        ${FW}/components/apps/tui/ls_cells_world.c)
    target_include_directories(lssim PRIVATE tools "${CMAKE_CURRENT_BINARY_DIR}")
    set_source_files_properties(${FW}/components/apps/tui/ls_cartocore.c ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c PROPERTIES COMPILE_OPTIONS "-fstack-usage;-fdump-ipa-cgraph;-fno-inline")
    set_property(SOURCE "${FW}/components/apps/tui/ls_cartocore.c" APPEND PROPERTY COMPILE_OPTIONS -UNDEBUG)
    target_compile_definitions(lssim PRIVATE LS_CARTOCORE_HOST=1
        LSSIM_CTILE_DEFAULT="${FW}/data/sample_mini.ctile")
    target_link_libraries(lssim cartocore_host)
    add_test(NAME test_wardrive_3d COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wardrive_3d.py" "$<TARGET_FILE:lssim>")
    if(NOT LSSIM_SWIPE)
        add_test(NAME test_wardrive_square_picker COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wardrive_3d.py" "$<TARGET_FILE:lssim>" --square-picker)
    endif()
    target_sources(lssim PRIVATE tools/lssim_map_seen.c)
    target_link_options(lssim PRIVATE -Wl,--wrap=cc_render)     # "map views: N drawn, M with something in them"
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME test_cartocore_cells_fixture COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/carto_cells_fixture.py" "${CC_ROOT}/tests/cells_fixture.py" "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_cartocore_cells_fixture PROPERTIES FIXTURES_SETUP carto_cells_inputs)
    add_test(NAME test_cartocore_cells COMMAND test_cartocore_cells "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_cartocore_cells PROPERTIES FIXTURES_REQUIRED carto_cells_inputs)
    # Per-tile degrade over a short arena. test_cartocore_cells renames files in
    # the fixture while it runs, hence the lock.
    add_executable(test_carto_degrade tests/test_carto_degrade.c "${CC_ROOT}/src/ingest/host_cellset.c")
    target_link_libraries(test_carto_degrade cartocore_host m)
    target_compile_options(test_carto_degrade PRIVATE -UNDEBUG)
    add_test(NAME test_carto_degrade COMMAND test_carto_degrade "${FW}/data/sample_mini.ctile" "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_carto_degrade test_cartocore_cells PROPERTIES RESOURCE_LOCK carto_cells_fixture_dir)
    set_tests_properties(test_carto_degrade PROPERTIES FIXTURES_REQUIRED carto_cells_inputs)
    add_test(NAME test_map_open_country COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_open_country.py" "$<TARGET_FILE:lssim>" "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_map_open_country PROPERTIES FIXTURES_REQUIRED carto_cells_inputs)
    add_test(NAME test_map_off_map COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_off_map.py" "$<TARGET_FILE:lssim>" "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_map_off_map PROPERTIES FIXTURES_REQUIRED carto_cells_inputs)
    add_test(NAME test_map_failed_view COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_failed_view.py" "$<TARGET_FILE:lssim>" "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_map_failed_view PROPERTIES FIXTURES_REQUIRED carto_cells_inputs)
    # The NYC archive is intentionally out of tree. No tests fetch it.
    set(LS_NYC_FIXTURE "$ENV{LS_NYC_FIXTURE}" CACHE PATH "Local NYC cell and FIELD replay directory")
    if(NOT LS_NYC_FIXTURE)
        set(LS_NYC_FIXTURE "${LS_INPUT_LS_NYC_FIXTURE}")
    endif()
    if(LS_NYC_FIXTURE)
        add_test(NAME test_nyc_inputs COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_nyc_inputs.py" "${LS_NYC_FIXTURE}")
        add_test(NAME test_map_nyc COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_nyc.py" "$<TARGET_FILE:lssim>" "${LS_NYC_FIXTURE}")
        add_test(NAME test_map_nyc_pixels COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_nyc_pixels.py" "$<TARGET_FILE:lssim>" "${LS_NYC_FIXTURE}")
        foreach(check pulse switch)
            add_test(NAME test_map_glass_${check} COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_glass.py" "$<TARGET_FILE:lssim>" "${LS_NYC_FIXTURE}" "${check}")
        endforeach()
        add_test(NAME test_map_weather COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_weather.py" "$<TARGET_FILE:lssim>" "${LS_NYC_FIXTURE}")
        add_test(NAME test_map_units COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_units.py" "$<TARGET_FILE:lssim>" "${LS_NYC_FIXTURE}")
    else()
        foreach(t nyc_inputs map_nyc map_nyc_pixels map_glass_pulse map_glass_switch map_weather map_units)
            ls_left_out(test_${t} "no New York replay folder (LS_NYC_FIXTURE)")
        endforeach()
    endif()
    add_test(NAME test_map_pan COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_pan.py" "$<TARGET_FILE:lssim>" "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_map_pan PROPERTIES FIXTURES_REQUIRED carto_cells_inputs)
    add_test(NAME test_desk_map_pan COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_desk_map_pan.py" "$<TARGET_FILE:lssim>" "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_desk_map_pan PROPERTIES FIXTURES_REQUIRED carto_cells_inputs RESOURCE_LOCK carto_cells_fixture_dir)
    foreach(case fixture_isolation picture_contract)
        add_test(NAME test_map_${case} COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_${case}.py" "$<TARGET_FILE:lssim>"
            "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
        set_tests_properties(test_map_${case} PROPERTIES FIXTURES_REQUIRED carto_cells_inputs)
    endforeach()
    # The cells test deliberately removes the live index and a tile. Protect
    # every consumer, including readers that copy the tree before running.
    set_tests_properties(test_map_open_country test_map_off_map test_map_failed_view
        test_map_pan test_map_fixture_isolation test_map_picture_contract
        PROPERTIES RESOURCE_LOCK carto_cells_fixture_dir)
    add_test(NAME test_map_gestures COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_gestures.py" "$<TARGET_FILE:lssim>"
        "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_map_gestures PROPERTIES FIXTURES_REQUIRED carto_cells_inputs RESOURCE_LOCK carto_cells_fixture_dir)
    foreach(case epoch close_shell io_guard snapshot regrid_cache)
        add_test(NAME test_map_${case} COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_worker.py" "$<TARGET_FILE:lssim>"
            "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture" ${case})
        set_tests_properties(test_map_${case} PROPERTIES FIXTURES_REQUIRED carto_cells_inputs
            RESOURCE_LOCK carto_cells_fixture_dir)
    endforeach()
    add_test(NAME test_map_dense_labels COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_dense_labels.py" "$<TARGET_FILE:lssim>"
        "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
    set_tests_properties(test_map_dense_labels PROPERTIES FIXTURES_REQUIRED carto_cells_inputs
        RESOURCE_LOCK carto_cells_fixture_dir)
    target_sources(lssim PRIVATE tests/map_atlas_checks.c)
    foreach(case wide seams priority desk_hold)
        add_test(NAME test_map_${case} COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_atlas.py" "$<TARGET_FILE:lssim>" ${case})
    endforeach()
    add_custom_target(test_carto_sd
        COMMAND "${CMAKE_COMMAND}" -E env
            "CARTOCORE_DIR=${CC_ROOT}"
            "CARTOCORE_LIBRARY=$<TARGET_FILE:cartocore_host>"
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_carto_sd.py"
        DEPENDS cartocore_host
        WORKING_DIRECTORY "${FW}"
        COMMENT "Testing production SD loader and archive re-download transactions")
    add_custom_target(test_carto_psram
        COMMAND "${CMAKE_COMMAND}" -E env "CARTOCORE_DIR=${CC_ROOT}"
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_carto_psram.py" "$<TARGET_FILE:lssim>"
        DEPENDS lssim
        WORKING_DIRECTORY "${FW}"
        COMMENT "Testing real MAP renders with board-sized PSRAM")
    # Stack/boundary audit describes production calls. Sanitizer-generated calls
    # belong to the separately instrumented lssim runtime, not this call graph.
    add_library(carto_stack_audit OBJECT
        ${FW}/components/apps/tui/ls_cartocore.c
        ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c)
    target_include_directories(carto_stack_audit PRIVATE
        $<TARGET_PROPERTY:lssim,INCLUDE_DIRECTORIES>)
    target_compile_definitions(carto_stack_audit PRIVATE
        $<TARGET_PROPERTY:lssim,COMPILE_DEFINITIONS>)
    target_link_libraries(carto_stack_audit PRIVATE
        $<TARGET_PROPERTY:lssim,LINK_LIBRARIES>)
    target_compile_options(carto_stack_audit PRIVATE -fno-sanitize=all)
    # The audit reads the MinGW/MSVC stack records of the bench build; other
    # hosts (glibc, its hardened _chk calls) are not what it reviews.
    if(WIN32)
        add_dependencies(lssim carto_stack_audit)
        add_custom_command(TARGET lssim POST_BUILD
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_carto_stack.py" "${CMAKE_CURRENT_BINARY_DIR}"
            COMMENT "Checking CartoCore TUI stack and file/flash boundary")
    endif()
endif()

ls_add_test(test_map_marks_async ${FW}/components/apps/tui/ls_geo.c)
target_include_directories(test_map_marks_async PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_rid ${FW}/components/apps/tui/ls_rid.c)
target_include_directories(test_rid PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_lap_wide ${FW}/app-sdk/lib/lap_wide.c ${FW}/app-sdk/lib/lap_wide_sweep.c)
target_include_directories(test_lap_wide PRIVATE ${FW}/app-sdk/lib)
# Digital video links by their symbols: the search over made-up air. `test_drone_video table 60` prints the rates.
ls_add_test(test_drone_video ${FW}/app-sdk/lib/lap_ofdm.c)
target_include_directories(test_drone_video PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/app-sdk/include ${FW}/app-sdk/lib)
target_compile_options(test_drone_video PRIVATE -O2)
# Check Wi-Fi frames through the firmware Remote ID reader.
ls_add_test(test_lap_air_rx ${FW}/app-sdk/lib/lap_air_rx.c)
target_include_directories(test_lap_air_rx PRIVATE ${FW}/app-sdk/lib ${FW}/app-sdk/include)
ls_add_test(test_lap_rid ${FW}/app-sdk/lib/lap_rid.c ${FW}/components/apps/tui/ls_rid.c)
target_include_directories(test_lap_rid PRIVATE ${FW}/components/apps/tui ${FW}/app-sdk/lib)
ls_add_test(test_lap_air_log ${FW}/app-sdk/lib/lap_air_log.c)
target_include_directories(test_lap_air_log PRIVATE ${FW}/app-sdk/lib)

ls_add_test(test_sweep ${FW}/components/apps/tui/ls_sweep.c ${FW}/components/apps/tui/ls_rid.c ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c)
target_include_directories(test_sweep PRIVATE ${LS_TUI_APP_INCLUDES})

target_sources(lssim PRIVATE tools/lssim_sweep.c)
target_sources(lssim PRIVATE tools/lssim_meters.c ${FW}/components/apps/tui/ls_meters.c
    ${FW}/components/apps/tui/ls_meters_rt.c ${FW}/components/apps/tui/screens/ext/scr_meters.c
    ${FW}/components/apps/tui/screens/ext/meters_eu.c ${FW}/components/apps/tui/ls_wmbus.c
    ${FW}/components/apps/tui/experiments/exp_wmbus.c ${FW}/app-sdk/lib/lap_meter.c)
ls_add_test(test_sweep_runtime ${FW}/main/ls_sweep_runtime.c ${FW}/components/apps/tui/ls_sweep.c ${FW}/components/apps/tui/ls_rid.c ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c
    ${FW}/components/apps/tui/ls_seen.c)
ls_add_test(test_sdio_rx_watchdog)
ls_add_test(test_ble_link_observer ${FW}/main/ble_link_observer.c ${FW}/components/apps/tui/ls_rid.c)
target_include_directories(test_ble_link_observer PRIVATE ${FW}/main ${LS_TUI_APP_INCLUDES})
target_sources(test_sweep_runtime PRIVATE ${FW}/components/lakeshark/radio/lr_reader_detect.c)
target_include_directories(test_sweep_runtime PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)

target_compile_definitions(test_sweep_runtime PRIVATE LS_SWEEP_DIR="${CMAKE_CURRENT_BINARY_DIR}/sweep-runtime")

ls_add_test(test_sweep_nvs ${FW}/components/apps/tui/ls_sweep.c ${FW}/components/apps/tui/ls_rid.c ${FW}/components/apps/tui/ls_sigs.c ${FW}/components/apps/tui/ls_tail.c)
target_include_directories(test_sweep_nvs BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sweep_platform)
target_include_directories(test_sweep_nvs PRIVATE ${LS_TUI_APP_INCLUDES})
target_compile_definitions(test_sweep_nvs PRIVATE ESP_PLATFORM=1)

ls_add_test(test_sweep_sound shims/notification_settings_fake.c)
target_compile_options(test_sweep_sound PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_sweep_sound PRIVATE -Wl,--gc-sections)

# Remote ID UI also links in router-only hosts that have no field worker.
target_compile_definitions(test_tui_router PRIVATE LS_FIELD_SAMPLE_STUB=1)

# SWEEP uses the shared vector canvas in the real TUI render tests.
foreach(sweep_render_target test_tui_render_cost test_tui_render_dump)
    target_sources(${sweep_render_target} PRIVATE ${FW}/components/apps/tui/ls_map_ink.c)
endforeach()

ls_add_test(test_sweep_find)
target_include_directories(test_sweep_find PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
target_compile_options(test_sweep_find PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_sweep_find PRIVATE -Wl,--gc-sections)
set_source_files_properties(tests/test_sweep_find.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")

if(Python3_Interpreter_FOUND)
    add_test(NAME test_compass_regressions COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_compass_regressions.py")
    add_test(NAME test_ble_scan COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ble_scan.py")
    add_test(NAME test_map_room COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_room.py")
    add_test(NAME test_mod_room COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mod_room.py")
    add_test(NAME test_wd_cell_search COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wd_cell_search.py")
    add_test(NAME test_mod_fetch COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mod_fetch.py")
    add_test(NAME test_module_pack COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_module_pack.py")
    add_test(NAME test_mod_unload COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mod_unload.py")
    add_test(NAME test_mod_stacks COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mod_stacks.py")
    add_test(NAME test_heap_slices COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_heap_slices.py")
    add_test(NAME test_list_check COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_list_check.py")
    add_test(NAME test_hosted_rpc_table COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_hosted_rpc_table.py")
    add_test(NAME test_static_tasks COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_static_tasks.py")
    add_test(NAME test_plain_check COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_plain_check.py")
    add_test(NAME test_app_holders COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_app_holders.py")
    add_test(NAME test_modules_list COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_modules_list.py")
    add_test(NAME test_wrap_check COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wrap_check.py")
    add_test(NAME test_console_upload_rows COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_console_upload_rows.py")
    add_test(NAME test_audio_reinit COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_audio_reinit.py")
    add_test(NAME test_mixer_output COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mixer_output.py")
    add_test(NAME test_mic_capture COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mic_capture.py")
    add_test(NAME test_audio_drop_accounting COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_audio_drop_accounting.py")
endif()

# Optional round-trip uses the actual, read-only Flipper app parser.
set(LS_FLIPPER_APP_DIR "${FW}/../ls-flipper-29" CACHE PATH "Flipper v2.10 app checkout for AUX decoder tests")
if(NOT EXISTS "${LS_FLIPPER_APP_DIR}/ls_link.c" AND LS_INPUT_LS_FLIPPER_APP_DIR)
    set(LS_FLIPPER_APP_DIR "${LS_INPUT_LS_FLIPPER_APP_DIR}")
endif()
if(EXISTS "${LS_FLIPPER_APP_DIR}/ls_link.c")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_flipper_aux_roundtrip
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_flipper_aux_roundtrip.py ${LS_FLIPPER_APP_DIR})
    endif()
else()
    ls_left_out(test_flipper_aux_roundtrip "no Flipper app checkout (LS_FLIPPER_APP_DIR)")
endif()

ls_add_test(test_wifi_store ${FW}/main/ls_wifi_sta_core.c)

# Host fixtures use repo-relative paths, as does verify.ps1's historical runner.
# Declare the cwd so direct CTest and the release gate exercise the same graph.
# Some write scratch files under bench/build (route GPX, lssim -o images), which
# only exists when that is the build directory; a build made elsewhere (the
# release worktrees) failed test_route_live and test_lssim_mesh_inspect on it.
file(MAKE_DIRECTORY "${FW}/bench/build")
get_property(LS_REGISTERED_TESTS DIRECTORY PROPERTY TESTS)
foreach(LS_TEST IN LISTS LS_REGISTERED_TESTS)
    get_property(LS_TEST_CWD TEST ${LS_TEST} PROPERTY WORKING_DIRECTORY)
    if(NOT LS_TEST_CWD)
        set_tests_properties(${LS_TEST} PROPERTIES WORKING_DIRECTORY "${FW}")
    endif()
endforeach()

# Identity-based live overlay placement regressions.
ls_add_test(test_map_label_sticky)

ls_add_test(test_adsb_rx
    ${APP}/adsb/uat_decode.c ${APP}/adsb/uat_stream.c ${APP}/adsb/uat_weather.c
    ${APP}/adsb/adsb_source.c
    ${FW}/components/lakeshark/radio/iq_app_control.c)
target_include_directories(test_adsb_rx PRIVATE
    ${APP}/adsb ${FW}/components/lakeshark/core)

ls_add_test(test_subghz_runtime tests/subghz_runtime/radio_fake.c
    ${APP}/rec/rec_lr_iq.c ${APP}/rec/rec_sidecar.c
    ${APP}/subghz/subghz_file.c
    ${APP}/subghz/subghz_remote.c
    ${APP}/rec/rec_ook24.c ${APP}/rec/rec_watch.c ${APP}/rec/rec_lr_ook.c ${APP}/rec/rec_scope.c ${FW}/components/lakeshark/radio/ls_fsk_capture.c
    ${APP}/rec/rec_ism.c ${APP}/rec/rec_fsk.c ${FW}/components/apps/tui/experiments/lr433_dec.c
    ${FW}/components/lakeshark/dsp/fsk_packet.c ${FW}/components/lakeshark/radio/ls_sub_fsk.c
    ${FW}/components/lakeshark/dsp/ls_floor.c)
target_include_directories(test_subghz_runtime PRIVATE tests/subghz_runtime)
target_compile_options(test_subghz_runtime PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_subghz_runtime PRIVATE -Wl,--gc-sections)
ls_add_test(test_wireless_backend ${FW}/components/apps/tui/ls_wireless_history.c)
target_include_directories(test_wireless_backend PRIVATE shims/hosted_fake ${FW}/main ${FW}/components/apps ${LS_TUI_APP_INCLUDES})
target_compile_definitions(test_wireless_backend PRIVATE CONFIG_LS_C6_LINK=1 CONFIG_LS_BLE_HEAD=1)

ls_add_test(test_hosted_sdr ${FW}/components/lakeshark/radio/radio_endpoint.c)
target_include_directories(test_hosted_sdr PRIVATE shims/hosted_fake ${APP}/cell ${FW}/main ${FW}/components/apps ${LS_TUI_APP_INCLUDES})
target_compile_definitions(test_hosted_sdr PRIVATE CONFIG_LS_BLE_HEAD=1)

add_test(NAME test_gps_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gps_ui.py $<TARGET_FILE:lssim>)

target_sources(test_flipper_fm_command PRIVATE ${FW}/components/lakeshark/core/ls_uart_claim.c)

ls_add_test(test_set_async)
# scr_settings.c draws its words through ls_tr (ls_i18n.h). A library of its
# own keeps -fwhole-program, which this suite compiles with, off that code.
add_library(ls_i18n_host STATIC ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/components/apps/tui/tuilib/tui_core.c)
target_include_directories(ls_i18n_host PRIVATE ${FW}/components/apps/tui ${FW}/bench/shims)
target_link_libraries(test_set_async ls_i18n_host)
target_sources(test_set_async PRIVATE tools/ls_power_host.c)
target_include_directories(test_set_async PRIVATE
    tests/set_shims ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark
    ${FW}/components/apps/tui ${FW}/components/lakeshark/board)
target_compile_options(test_set_async PRIVATE -O2 -fwhole-program -ffunction-sections -fdata-sections)
target_link_options(test_set_async PRIVATE -Wl,--gc-sections)
file(GLOB MESH_HOST_ED ${FW}/components/meshcore/upstream/ed25519/*.c)
# Upstream ref10 ed25519 left-shifts negative values by design (ge.c select).
if(LS_SANITIZE)
    set_source_files_properties(${MESH_HOST_ED} PROPERTIES COMPILE_OPTIONS "-fno-sanitize=shift")
endif()
add_executable(test_mesh_backend tests/test_mesh_backend.cpp tests/mesh_backend_fakes.cpp
    tests/radios_host.c
    ${FW}/components/meshcore/upstream/src/Dispatcher.cpp
    ${FW}/components/meshcore/upstream/src/Mesh.cpp
    ${FW}/components/meshcore/upstream/src/Packet.cpp
    ${FW}/components/meshcore/upstream/src/Identity.cpp
    ${FW}/components/meshcore/upstream/src/helpers/AdvertDataHelpers.cpp
    ${FW}/components/meshcore/ls_mesh_inspect.c
    ${FW}/components/meshcore/ls_tshare.c ${FW}/components/lakeshark/radio/tx_policy.c
    ${FW}/components/lakeshark/core/ls_nodes.c
    ${FW}/components/lakeshark/core/ls_decoded.c
    ${MESH_HOST_ED})
target_link_libraries(test_mesh_backend ls_harness m)
target_include_directories(test_mesh_backend BEFORE PRIVATE
    ${FW}/bench/shims/mesh ${FW}/bench/shims
    ${FW}/components/meshcore/compat ${FW}/components/meshcore/upstream/src
    ${FW}/components/meshcore/upstream/ed25519 ${FW}/components/meshcore
    ${FW}/components/lakeshark ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark/board ${FW}/components/lakeshark/radio)
target_compile_definitions(test_mesh_backend PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
target_compile_options(test_mesh_backend PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_mesh_backend PRIVATE -Wl,--gc-sections)
add_test(NAME test_mesh_backend COMMAND test_mesh_backend)
add_executable(test_mesh_backend2 tests/test_mesh_backend.cpp tests/mesh_backend_fakes.cpp
    tests/radios_host.c tests/mesh_dual_fakes.c
    ${FW}/components/meshcore/upstream/src/Dispatcher.cpp
    ${FW}/components/meshcore/upstream/src/Mesh.cpp
    ${FW}/components/meshcore/upstream/src/Packet.cpp
    ${FW}/components/meshcore/upstream/src/Identity.cpp
    ${FW}/components/meshcore/upstream/src/helpers/AdvertDataHelpers.cpp
    ${FW}/components/meshcore/ls_mesh_inspect.c
    ${FW}/components/meshcore/ls_tshare.c ${FW}/components/lakeshark/radio/tx_policy.c
    ${FW}/components/lakeshark/core/ls_nodes.c
    ${FW}/components/lakeshark/core/ls_decoded.c
    ${MESH_HOST_ED})
target_link_libraries(test_mesh_backend2 ls_harness m)
target_include_directories(test_mesh_backend2 BEFORE PRIVATE
    ${FW}/bench/shims/mesh ${FW}/bench/shims
    ${FW}/components/meshcore/compat ${FW}/components/meshcore/upstream/src
    ${FW}/components/meshcore/upstream/ed25519 ${FW}/components/meshcore
    ${FW}/components/lakeshark ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark/board ${FW}/components/lakeshark/radio
    ${FW}/components/lakeshark/radio/lrb ${FW}/components/lakeshark/radio/lr2021_iq)
target_compile_definitions(test_mesh_backend2 PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1
    LS_RADIOS_LOCAL=2 LS_RADIOS_LRB=1 LS_MESH_TEST_DUAL=1)
target_compile_options(test_mesh_backend2 PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_mesh_backend2 PRIVATE -Wl,--gc-sections)
add_test(NAME test_mesh_backend2 COMMAND test_mesh_backend2)

ls_add_test(test_lrb_mesh
    ${FW}/components/lakeshark/radio/lrb/lrb_mesh.c
    ${FW}/components/lakeshark/radio/tx_policy.c
    ${FW}/components/lakeshark/board/ls_lora.c
    ${FW}/components/lakeshark/board/ls_lora_port.c
    ${FW}/components/lakeshark/board/ls_lora_sx126x.c
    ${FW}/components/lakeshark/board/ls_lora_lr20xx.c
    ${FW}/components/lakeshark/board/ls_spi.c)
target_include_directories(test_lrb_mesh PRIVATE
    ${FW}/components/lakeshark/radio/lrb ${FW}/components/lakeshark/radio/lr2021_iq
    ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/board ${FW}/components/lakeshark
    ${FW}/bench/shims)
target_compile_definitions(test_lrb_mesh PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

ls_add_test(test_tshare ${FW}/components/meshcore/ls_tshare.c ${FW}/components/lakeshark/radio/tx_policy.c)
target_include_directories(test_tshare PRIVATE ${FW}/components/meshcore
    ${FW}/components/lakeshark/board ${FW}/components/lakeshark ${FW}/components/lakeshark/radio)

ls_add_test(test_radios_lease tests/radios_remote_fake.c)
target_include_directories(test_radios_lease PRIVATE ${FW}/components/lakeshark/radio
    ${FW}/components/lakeshark/board ${FW}/components/lakeshark)
add_executable(test_radios_lease1 tests/test_radios_lease.c tests/radios_remote_fake.c)
target_link_libraries(test_radios_lease1 ls_harness m)
target_include_directories(test_radios_lease1 PRIVATE ${FW}/components/lakeshark/radio
    ${FW}/components/lakeshark/board ${FW}/components/lakeshark)
target_compile_definitions(test_radios_lease1 PRIVATE LS_RADIOS_LOCAL=1)
add_test(NAME test_radios_lease1 COMMAND test_radios_lease1)

# Nothing keeps the LoRa chip from the app on screen: every SUB-GHZ activity
# on the chip, left for every other app that wants it (production runtime and
# production lease).
add_executable(test_radio_release tests/test_radio_release.c tests/radio_release/lease.cpp
    tests/mesh_backend_fakes.cpp tests/radio_release/radios.c
    ${FW}/components/meshcore/upstream/src/Dispatcher.cpp
    ${FW}/components/meshcore/upstream/src/Mesh.cpp
    ${FW}/components/meshcore/upstream/src/Packet.cpp
    ${FW}/components/meshcore/upstream/src/Identity.cpp
    ${FW}/components/meshcore/upstream/src/helpers/AdvertDataHelpers.cpp
    ${FW}/components/meshcore/ls_mesh_inspect.c
    ${FW}/components/meshcore/ls_tshare.c ${FW}/components/lakeshark/radio/tx_policy.c
    ${FW}/components/lakeshark/core/ls_nodes.c
    ${MESH_HOST_ED}
    ${APP}/rec/rec_lr_iq.c ${APP}/rec/rec_sidecar.c
    ${APP}/subghz/subghz_file.c
    ${APP}/subghz/subghz_remote.c
    ${APP}/rec/rec_ook24.c ${APP}/rec/rec_watch.c ${APP}/rec/rec_lr_ook.c ${APP}/rec/rec_scope.c ${FW}/components/lakeshark/radio/ls_fsk_capture.c
    ${APP}/rec/rec_ism.c ${APP}/rec/rec_fsk.c ${FW}/components/apps/tui/experiments/lr433_dec.c
    ${FW}/components/lakeshark/dsp/fsk_packet.c ${FW}/components/lakeshark/radio/ls_sub_fsk.c
    ${FW}/components/lakeshark/dsp/ls_floor.c)
target_link_libraries(test_radio_release ls_harness m)
target_include_directories(test_radio_release BEFORE PRIVATE
    tests/subghz_runtime
    ${FW}/bench/shims/mesh ${FW}/bench/shims
    ${FW}/components/meshcore/compat ${FW}/components/meshcore/upstream/src
    ${FW}/components/meshcore/upstream/ed25519 ${FW}/components/meshcore
    ${FW}/components/lakeshark ${FW}/components/lakeshark/core
    ${FW}/components/lakeshark/board ${FW}/components/lakeshark/radio
    ${FW}/components/lakeshark/dsp)
target_compile_definitions(test_radio_release PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
target_compile_options(test_radio_release PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_radio_release PRIVATE -Wl,--gc-sections)
add_test(NAME test_radio_release COMMAND test_radio_release)

# The ed25519 base table computed at run time (components/meshcore), against
# upstream's constant table and RFC 8032.
set(MESH_HOST_ED_NO_GE ${MESH_HOST_ED})
list(FILTER MESH_HOST_ED_NO_GE EXCLUDE REGEX "/ge\.c$")
ls_add_test(test_ed25519_base tests/ed25519_ge_upstream.c
    ${FW}/components/meshcore/ls_ed25519_base.c ${MESH_HOST_ED_NO_GE})
target_include_directories(test_ed25519_base PRIVATE
    ${FW}/components/meshcore/upstream/ed25519 ${FW}/components/meshcore)
if(LS_SANITIZE)
    set_source_files_properties(tests/ed25519_ge_upstream.c ${FW}/components/meshcore/ls_ed25519_base.c
        PROPERTIES COMPILE_OPTIONS "-fno-sanitize=shift")
endif()

ls_add_test(test_map_place_search
    ${FW}/components/apps/tui/ls_motion.c
    ${FW}/components/apps/tui/ls_tui_ui.c
    ${FW}/components/apps/tui/ls_icons.c
    ${FW}/components/apps/tui/tuilib/tui_core.c ${FW}/components/apps/tui/ls_i18n.c
    ${FW}/bench/shims/tui_hw_stubs.c
    ${FW}/bench/shims/ls_touch_held_none.c)
target_include_directories(test_map_place_search PRIVATE ${LS_TUI_APP_INCLUDES} ${CARTO}/include)
target_compile_definitions(test_map_place_search PRIVATE LS_CARTOCORE_HOST=1)
target_compile_options(test_map_place_search PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_map_place_search PRIVATE -Wl,--gc-sections)
ls_add_test(test_tiles_open)
target_include_directories(test_tiles_open PRIVATE ${LS_TUI_APP_INCLUDES} ${CARTO}/include)
target_compile_definitions(test_tiles_open PRIVATE LS_CARTOCORE_HOST=1)
target_compile_options(test_tiles_open PRIVATE -ffunction-sections -fdata-sections -fwhole-program)
target_link_options(test_tiles_open PRIVATE -Wl,--gc-sections)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_tiles_queue COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tiles_queue.py")
    add_test(NAME test_tiles_queue_budget COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tiles_queue_budget.py")
    add_test(NAME test_cells_progress_budget COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cells_progress_budget.py")
    add_test(NAME test_cells_states_budget COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cells_states_budget.py"
        "${CMAKE_C_COMPILER}" "${CMAKE_CURRENT_BINARY_DIR}/cells-states-budget")
    add_test(NAME test_cells_digest_budget COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cells_digest_budget.py"
        "${CMAKE_C_COMPILER}" "${CMAKE_CURRENT_BINARY_DIR}/cells-digest-budget")
    add_test(NAME test_cells_retry COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cells_retry.py"
        "${CMAKE_C_COMPILER}" "${CMAKE_CURRENT_BINARY_DIR}/cells-retry")
    add_test(NAME test_cells_readable COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cells_readable.py"
        "${CMAKE_C_COMPILER}" "${CMAKE_CURRENT_BINARY_DIR}/cells-readable")
    add_test(NAME test_tiles_state COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_tiles_state.py")
endif()

ls_add_test(test_rec_catch_core ${APP}/rec/rec_catch_core.c ${APP}/subghz/subghz_file.c
    ${FW}/components/lakeshark/radio/ls_sub_fsk.c)
add_test(NAME test_rec_catch_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rec_catch_ui.py $<TARGET_FILE:lssim>)
ls_add_test(test_rec_catch_runtime ${APP}/rec/rec_catch_core.c ${APP}/rec/rec_catch_chan.c
    ${APP}/rec/rec_ism.c ${APP}/rec/rec_fsk.c
    ${APP}/subghz/subghz_file.c ${FW}/components/lakeshark/radio/ls_sub_fsk.c
    ${FW}/components/apps/tui/experiments/lr433_dec.c)
target_include_directories(test_rec_catch_runtime PRIVATE ${FW}/components/lakeshark)
target_compile_definitions(test_rec_catch_runtime PRIVATE LS_SX_IQ_HOST=1)
target_compile_options(test_rec_catch_runtime PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_rec_catch_runtime PRIVATE -Wl,--gc-sections)
get_property(_catch_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_target IN LISTS _catch_targets)
    get_target_property(_sources ${_target} SOURCES)
    if("${_sources}" MATCHES "scr_rec\\.c")
        target_sources(${_target} PRIVATE
            ${FW}/components/apps/tui/ls_catch_ui.c
            ${FW}/components/lakeshark/apps/rec/rec_catch_chan.c
            ${FW}/bench/shims/rec_catch_unavailable.c)
    endif()
endforeach()
set(UAT_CORE ${APP}/adsb/uat_decode.c ${APP}/adsb/uat_stream.c ${APP}/adsb/uat_weather.c)
target_sources(lssim PRIVATE ${APP}/adsb/uat_stream.c)
ls_add_test(test_air_log ${UAT_CORE}
    ${FW}/app-sdk/lib/lap_air_log.c
    ${APP}/adsb/air_log.c
    ${APP}/adsb/air_tape.c
    ${APP}/adsb/mode-s.c
    ${APP}/adsb/adsb_decode.c
    ${APP}/adsb/adsb_state.c)
target_compile_definitions(test_air_log PRIVATE LS_ADSB_LOG_DIR="airlogs")
target_include_directories(test_air_log PRIVATE ${APP}/adsb ${FW}/components/lakeshark/audio ${FW}/bench/shims)
ls_add_test(test_uat ${UAT_CORE} ${APP}/adsb/adsb_state.c)
add_executable(uat_replay uat_replay.c ${UAT_CORE} ${APP}/adsb/adsb_state.c)
target_link_libraries(uat_replay m)

ls_add_test(test_rec_catch_chan ${APP}/rec/rec_catch_chan.c ${APP}/rec/rec_catch_core.c)
ls_add_test(test_rec_catch_budget ${APP}/rec/rec_catch_core.c)

ls_add_test(test_rec_catch_fsk ${APP}/rec/rec_catch_core.c)
ls_add_test(test_rec_catch_spurs ${APP}/rec/rec_catch_core.c)
# The waterfall without a panel: its history draws in cells.
foreach(wf_cells test_tui_waterfall_claim test_falls_display test_tui_waterfall_scale test_tui_waterfall_stall)
    target_compile_definitions(${wf_cells} PRIVATE LS_TUI_IMAGE_STUB=1)
endforeach()
foreach(wf_opt test_tui_waterfall_claim test_falls_display test_tui_waterfall_scale test_tui_waterfall_stall test_wf_span_mark)
    target_sources(${wf_opt} PRIVATE shims/ls_opt_none.c)
endforeach()
foreach(no_files test_tui_p25_screen test_desk_wm test_tui_render_cost)
    target_sources(${no_files} PRIVATE shims/files_show_none.c)
endforeach()
foreach(wf_cells test_tui_router test_tui_p25_screen)
    target_compile_definitions(${wf_cells} PRIVATE LS_TUI_THEME_STUB=1)
endforeach()

# Optional read-only historical adapter comparison, using the same finite producer.
set(CATCH_BASELINE_DIR "" CACHE PATH "CATCH adapter/core snapshot for cadence regression")
if(CATCH_BASELINE_DIR)
    add_executable(test_rec_catch_baseline tests/test_rec_catch_runtime.c
        ${CATCH_BASELINE_DIR}/rec_catch_core.c ${APP}/subghz/subghz_file.c
        ${FW}/components/lakeshark/radio/ls_sub_fsk.c
        ${FW}/components/apps/tui/experiments/lr433_dec.c)
    target_link_libraries(test_rec_catch_baseline ls_harness m)
    target_include_directories(test_rec_catch_baseline PRIVATE
        ${FW}/components/lakeshark ${APP}/rec)
    target_compile_definitions(test_rec_catch_baseline PRIVATE
        CATCH_ADAPTER_SOURCE="${CATCH_BASELINE_DIR}/rec_catch.c")
    target_compile_options(test_rec_catch_baseline PRIVATE -ffunction-sections -fdata-sections)
    target_link_options(test_rec_catch_baseline PRIVATE -Wl,--gc-sections)
    add_test(NAME test_rec_catch_baseline COMMAND test_rec_catch_baseline finite_producer_board_cost)
endif()

ls_add_test(test_pocsag_iq ${APP}/fm/pocsag.c
    ${FW}/components/apps/tui/experiments/pager_iq.c)
target_include_directories(test_pocsag_iq PRIVATE
    ${FW}/components/apps/tui/experiments)

# Compile the real ESP capture adapter with a controlled host producer task.
add_executable(test_pager_iq_radio tests/test_pager_iq_radio.c
    ${FW}/components/apps/tui/experiments/pager_iq_radio.c
    ${FW}/components/apps/tui/experiments/pager_iq.c
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c
    ${FW}/bench/shims/lr_wf_session_off.c)
target_include_directories(test_pager_iq_radio PRIVATE
    ${FW}/components/apps/tui/experiments ${FW}/components/lakeshark/dsp
    ${FW}/components/lakeshark/radio)
target_compile_definitions(test_pager_iq_radio PRIVATE ESP_PLATFORM=1)
target_link_libraries(test_pager_iq_radio PRIVATE Threads::Threads m)
add_test(NAME test_pager_iq_radio COMMAND test_pager_iq_radio)
set_tests_properties(test_pager_iq_radio PROPERTIES TIMEOUT 30)
# The same adapter with WIDE I/Q on: the shared LR session as its producer.
add_executable(test_pager_iq_wide tests/test_pager_iq_wide.c
    ${FW}/components/apps/tui/experiments/pager_iq_radio.c
    ${FW}/components/apps/tui/experiments/pager_iq.c
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c)
target_include_directories(test_pager_iq_wide PRIVATE
    ${FW}/components/apps/tui/experiments ${FW}/components/lakeshark/dsp
    ${FW}/components/lakeshark/radio)
target_compile_definitions(test_pager_iq_wide PRIVATE ESP_PLATFORM=1)
target_link_libraries(test_pager_iq_wide PRIVATE m)
add_test(NAME test_pager_iq_wide COMMAND test_pager_iq_wide)

ls_add_test(test_fm_lr ${APP}/fm/fm_lr_dsp.c ${APP}/fm/fm_dsp.c)
ls_add_test(test_fm_lr_dc ${APP}/fm/fm_lr_dsp.c ${APP}/fm/fm_dsp.c)

add_library(fm_lr_backend_compile OBJECT ${APP}/fm/app_fm.c)
target_include_directories(fm_lr_backend_compile PRIVATE
    ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark ${FW}/components/lakeshark/rx
    ${APP}/acars ${FW}/components/acars ${FW}/components/meshcore ${APP}/digi)

ls_add_test(test_fm_lr_runtime ${APP}/fm/fm_lr_dsp.c ${APP}/fm/fm_dsp.c
    ${APP}/fm/fm_tone.c ${APP}/fm/fm_mode_handoff.c shims/digi_sink_stub.c
    ${FW}/components/lakeshark/rx/ls_rx_head.c ${FW}/components/lakeshark/core/ls_decoded.c
    ${FW}/components/lakeshark/rx/ls_rx_front.c ${FW}/components/lakeshark/rx/rx_voice.c
    shims/rx_fm_plugins_host.c shims/lr_wf_session_off.c)
target_include_directories(test_fm_lr_runtime PRIVATE
    ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark ${FW}/components/lakeshark/rx
    ${APP}/acars ${FW}/components/acars ${FW}/components/meshcore ${APP}/digi)
target_compile_options(test_fm_lr_runtime PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_fm_lr_runtime PRIVATE -Wl,--gc-sections)

set_source_files_properties(tests/test_fm_lr_runtime.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")

# RX HEAD (components/lakeshark/rx): plugin contract, head core and front.
set(RX ${FW}/components/lakeshark/rx)
set(RX_CORE_SRCS ${RX}/ls_rx_head.c ${RX}/ls_rx_front.c ${APP}/fm/fm_lr_dsp.c ${APP}/fm/fm_dsp.c
    ${FW}/components/lakeshark/core/ls_decoded.c)
set(RX_INCLUDES ${RX} ${APP}/fm ${FW}/components/lakeshark ${FW}/components/lakeshark/core)
ls_add_test(test_rx_head ${RX_CORE_SRCS})
target_include_directories(test_rx_head PRIVATE ${RX_INCLUDES})
ls_add_test(test_rx_exp ${RX_CORE_SRCS} ${FW}/components/apps/tui/rx_panels/rx_exp.c)
target_include_directories(test_rx_exp PRIVATE ${RX_INCLUDES} ${FW}/components/apps/tui)
ls_add_test(test_rx_pocsag_plugin ${RX_CORE_SRCS} ${RX}/rx_pocsag.c ${APP}/fm/pocsag.c)
target_include_directories(test_rx_pocsag_plugin PRIVATE ${RX_INCLUDES} fixtures)
ls_add_test(test_rx_multi ${RX_CORE_SRCS} ${RX}/rx_pocsag.c ${RX}/rx_voice.c ${APP}/fm/pocsag.c
    ${APP}/fm/fm_tone.c ${RX}/rx_fm_data.c ${APP}/fm/flex.c ${APP}/fm/aprs.c ${APP}/fm/aprs_store.c
    ${APP}/fm/same.c ${APP}/fm/same_store.c ${APP}/fm/ais.c ${APP}/fm/ais_store.c
    ${APP}/acars/acars.c ${APP}/acars/acars_msk.c ${APP}/acars/acars_resample.c ${APP}/acars/acars_app.c
    ${APP}/fm/fm_lifecycle.c ${APP}/adsb/adsb_state.c ${APP}/adsb/ls_air_id.c fixtures/flex_gen.c)
target_include_directories(test_rx_multi PRIVATE ${RX_INCLUDES} fixtures ${APP}/acars ${APP}/adsb)
ls_add_test(test_rx_vdl2 ${FW}/bench/fixtures/vdl2_gen.c ${RX}/vdl2_air.c ${RX_CORE_SRCS} ${RX}/rx_vdl2.c
    ${APP}/vdl2/vdl2.c ${APP}/vdl2/vdl2_burst.c ${APP}/vdl2/vdl2_avlc.c ${APP}/vdl2/vdl2_rs.c
    ${APP}/acars/acars_app.c ${APP}/adsb/adsb_state.c ${APP}/adsb/ls_air_id.c ${APP}/fm/fm_lifecycle.c)
target_include_directories(test_rx_vdl2 PRIVATE ${RX_INCLUDES} ${FW}/bench/fixtures ${APP}/vdl2 ${APP}/acars ${APP}/adsb)

# Existing pager adapter now taps checked IQ; link that dependency on host too.
target_sources(test_pager_iq_radio PRIVATE
    ${FW}/components/lakeshark/dsp/lr_iq_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c)

# DIAG usb-a port row: charging from USB-C is not battery alone (discussion 29).
ls_add_test(test_usba_port)
target_include_directories(test_usba_port PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_gauge_refresh ${FW}/components/lakeshark/board/ls_gauge.c)
target_compile_definitions(test_gauge_refresh PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)

foreach(posture portrait landscape)
    set(status_rotation)
    if(posture STREQUAL "landscape")
        set(status_rotation -l)
    endif()
    add_test(NAME test_switch_status_${posture}
        COMMAND ${CMAKE_COMMAND} -E env LSSIM_STATUS_AUDIT=1
        $<TARGET_FILE:lssim> fm ${status_rotation} -f 15
        -x "+o,@esc,@esc,@tab,~15,@tab,~15"
        -o "${CMAKE_CURRENT_BINARY_DIR}/switch-status-${posture}.bmp")
endforeach()

foreach(tray_target test_tui_screens test_tui_p25_screen test_tui_render_cost test_tui_render_dump)
    target_sources(${tray_target} PRIVATE ${FW}/components/apps/tui/ls_slide.c)
endforeach()

# Link-time allocation interception includes libc and heap_caps shim allocations.
foreach(switch_target test_tui_screens test_tui_p25_screen test_wf_source test_pixel_wf test_lr_iq_spectrum)
    target_sources(${switch_target} PRIVATE tests/switch_budget.c)
    target_link_options(${switch_target} PRIVATE -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc)
endforeach()

target_link_options(test_radio_endpoint PRIVATE -Wl,--wrap=xSemaphoreTake)

foreach(boundary nvs_get_u8 nvs_get_i8 nvs_get_u32 nvs_get_i32 nvs_get_u64)
    target_link_options(test_tui_p25_screen PRIVATE "-Wl,--wrap=${boundary}")
endforeach()

foreach(boundary ls_lora_hw_lock spi_device_transmit spi_device_polling_transmit
        nvs_set_u8 nvs_set_i8 nvs_set_u32 nvs_set_i32 nvs_set_u64 nvs_commit
        nvs_get_u8 nvs_get_i8 nvs_get_u32 nvs_get_i32 nvs_get_u64)
    target_link_options(test_tui_screens PRIVATE "-Wl,--wrap=${boundary}")
endforeach()

# DETECTOR is an SD app (app-sdk/apps/detector): its engine as the app builds
# it, and the rules file the board ships, read by repo-relative path.
ls_add_test(test_detector_app ${FW}/app-sdk/apps/detector/det_engine.c)
target_include_directories(test_detector_app PRIVATE ${FW}/app-sdk/apps/detector)
ls_add_test(test_detector_try ${FW}/app-sdk/apps/detector/det_try.c ${FW}/app-sdk/apps/detector/det_engine.c)
target_include_directories(test_detector_try PRIVATE ${FW}/app-sdk/apps/detector)
# BUGHUNT's tag watch (app-sdk/apps/bughunt/bh_tags.c, once the BLE WATCH
# app): its tracker engine as the app builds it; test_ble_apps_sim runs the
# app itself in lssim over a synthetic capture.
ls_add_test(test_bughunt_tags ${FW}/app-sdk/apps/bughunt/bh_tags.c)
target_include_directories(test_bughunt_tags PRIVATE ${FW}/app-sdk/apps/bughunt)
# BUGHUNT's ids.bin reader: header, tables, the block search.
ls_add_test(test_bughunt_ids ${FW}/app-sdk/apps/bughunt/bh_ids.c ${FW}/app-sdk/lib/lap_ids.c ${FW}/app-sdk/lib/lap_ids_fmt.c)
target_include_directories(test_bughunt_ids PRIVATE ${FW}/app-sdk/apps/bughunt ${FW}/app-sdk/lib ${FW}/app-sdk/include)
# lap_ids (app-sdk/lib): the shared Bluetooth name file, owner names, remembered devices.
ls_add_test(test_lap_ids ${FW}/app-sdk/lib/lap_ids.c ${FW}/app-sdk/lib/lap_ids_fmt.c)
target_include_directories(test_lap_ids PRIVATE ${FW}/app-sdk/lib ${FW}/app-sdk/include)
# lap_sky (app-sdk/lib): where to look for a drone or a plane, and how near it will pass, against made-up flights.
ls_add_test(test_lap_sky ${FW}/app-sdk/lib/lap_sky.c)
target_include_directories(test_lap_sky PRIVATE ${FW}/app-sdk/lib)
# lap_spot (app-sdk/lib): where a transmitter stands, against made-up drives.
ls_add_test(test_lap_spot ${FW}/app-sdk/lib/lap_spot.c)
target_include_directories(test_lap_spot PRIVATE ${FW}/app-sdk/lib)
# SUB-GHZ's comparison of presses (with lap_press and lap_bits from app-sdk/lib) on made-up remotes.
ls_add_test(test_subghz_presses ${FW}/components/apps/tui/subghz_presses.c ${FW}/app-sdk/lib/lap_press.c ${FW}/app-sdk/lib/lap_bits.c)
target_include_directories(test_subghz_presses PRIVATE ${FW}/components/apps/tui ${FW}/app-sdk/lib)
# lap_room (app-sdk/lib): in this room or next door, against made-up rooms.
ls_add_test(test_lap_room ${FW}/app-sdk/lib/lap_room.c)
target_include_directories(test_lap_room PRIVATE ${FW}/app-sdk/lib)
# lap_blelist (app-sdk/lib): BLE EXPLORER's device list: kinds, rotating addresses merged by advert shape, stable order, hold, age-out, filters.
ls_add_test(test_lap_blelist ${FW}/app-sdk/lib/lap_blelist.c)
target_include_directories(test_lap_blelist PRIVATE ${FW}/app-sdk/lib)
# ls_ble_names (components/apps/tui): the firmware's Bluetooth names over lap_ids_fmt: cache, worker pass, reloads, learning.
ls_add_test(test_ls_ble_names ${FW}/components/apps/tui/ls_ble_names.c ${FW}/app-sdk/lib/lap_ids_fmt.c)
target_include_directories(test_ls_ble_names PRIVATE ${FW}/components/apps/tui ${FW}/app-sdk/lib)
# BLE EXPLORER (app-sdk/apps/ble_explorer): its GATT walk, decoders and JSON.
ls_add_test(test_ble_explorer_app ${FW}/app-sdk/apps/ble_explorer/bx_core.c)
target_include_directories(test_ble_explorer_app PRIVATE ${FW}/app-sdk/apps/ble_explorer ${FW}/app-sdk/include)
# BLE EXPLORER flows: parser, built-in list, runs a step a frame, AirSync decode.
ls_add_test(test_ble_explorer_flow ${FW}/app-sdk/apps/ble_explorer/bx_flow.c ${FW}/app-sdk/apps/ble_explorer/bx_core.c
    ${FW}/app-sdk/apps/ble_explorer/bx_flows_builtin.c)
target_include_directories(test_ble_explorer_flow PRIVATE ${FW}/app-sdk/apps/ble_explorer ${FW}/app-sdk/include)
target_compile_definitions(test_ble_explorer_flow PRIVATE BX_FLOWS_TXT="${FW}/app-sdk/apps/ble_explorer/flows/ble-flows.txt")
# BLE EXPLORER names: card names before built-in ones, NAME saving, learned device names (lap_ids on a fake card).
ls_add_test(test_ble_explorer_names ${FW}/app-sdk/apps/ble_explorer/bx_core.c ${FW}/app-sdk/lib/lap_ids.c ${FW}/app-sdk/lib/lap_ids_fmt.c)
target_include_directories(test_ble_explorer_names PRIVATE ${FW}/app-sdk/apps/ble_explorer ${FW}/app-sdk/lib ${FW}/app-sdk/include)
set_tests_properties(test_detector_app PROPERTIES WORKING_DIRECTORY ${FW})
# What the board hands a detector app (SDK 2.2 lap_seen_*): the queue, the
# pseudonyms and drone watch's own alert when no app takes it.
ls_add_test(test_seen ${FW}/components/apps/tui/ls_seen.c)
target_include_directories(test_seen PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)

ls_add_test(test_ble_range ${FW}/main/ble_link_legacy.c)
target_include_directories(test_ble_range PRIVATE ${FW}/main)

ls_add_test(test_dronelink ${FW}/components/apps/tui/ls_dronelink.c)
target_include_directories(test_dronelink PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark ${FW}/components/meshcore)
set_tests_properties(test_ble_range test_dronelink PROPERTIES WORKING_DIRECTORY "${FW}")
ls_add_test(test_map_share
    ${FW}/components/apps/tui/ls_map_share.c
    ${FW}/components/apps/tui/ls_map_marks.c
    ${FW}/components/apps/tui/ls_geo.c)
target_include_directories(test_map_share PRIVATE ${FW}/components/apps/tui)

ls_add_test(test_map_share_ui tests/map_share_stubs.c ${FW}/components/apps/tui/ls_map_share.c
    ${FW}/components/apps/tui/ls_map_marks.c ${FW}/components/apps/tui/ls_geo.c)
target_include_directories(test_map_share_ui PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${CARTO}/include)
target_compile_options(test_map_share_ui PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_map_share_ui PRIVATE -Wl,--gc-sections)
set_source_files_properties(tests/test_map_share_ui.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")

ls_add_test(test_map_share_mesh)
target_include_directories(test_map_share_mesh PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${CARTO}/include)
target_compile_options(test_map_share_mesh PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_map_share_mesh PRIVATE -Wl,--gc-sections)
set_source_files_properties(tests/test_map_share_mesh.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")

# Production MAP touch journeys and portrait/landscape review stills.
add_test(NAME test_voice_tray COMMAND ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_voice_tray.py" "$<TARGET_FILE:lssim>")
add_test(NAME test_map_touch COMMAND ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_touch.py" "$<TARGET_FILE:lssim>")
add_test(NAME test_map_start COMMAND ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_start.py" "$<TARGET_FILE:lssim>")
add_test(NAME test_map_preview_style COMMAND ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_preview_style.py" "$<TARGET_FILE:lssim>")
# BUGHUNT's tag watch and BLE EXPLORER in lssim: a generated advertising
# capture, both screen shapes, the following alert, the card log and the GATT JSON.
add_test(NAME test_ble_apps_sim COMMAND ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ble_apps_sim.py" "$<TARGET_FILE:lssim>")
add_test(NAME test_mix_scope_sim COMMAND ${Python3_EXECUTABLE}
    "${FW}/app-sdk/tests/test_mix_scope_sim.py" "$<TARGET_FILE:lssim>")
# BLE EXPLORER's SCAN list in a busy room (lssim bleflood): one row a device,
# the order holds while the cursor moves, HOLD, FILTER, SORT, and ACTIONS
# (flows, write, advertise) from a row.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ble_explorer_list_sim.py")
    add_test(NAME test_ble_explorer_list_sim COMMAND ${Python3_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ble_explorer_list_sim.py" "$<TARGET_FILE:lssim>")
endif()

# Opt-in example: normal simulator builds keep the production directory.
option(LS_EXAMPLE_APP "Enable the native example in lssim" OFF)
if(LS_EXAMPLE_APP)
    target_sources(lssim PRIVATE ${FW}/components/apps/tui/apps/example_app.c)
    target_compile_definitions(lssim PRIVATE CONFIG_LS_EXAMPLE_APP=1)
    add_test(NAME test_example_app COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_example_app.py
        $<TARGET_FILE:lssim> ${CMAKE_CURRENT_BINARY_DIR}/example-renders
        ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER} ${CMAKE_NM})
endif()

# ACARS through each receive chain: AM envelope from RTL and LR2021 I/Q.
ls_add_test(test_acars_am_chain
    ${FW}/bench/fixtures/acars_gen.c
    ${APP}/acars/acars.c ${APP}/acars/acars_msk.c ${APP}/acars/acars_resample.c
    ${APP}/fm/fm_dsp.c ${APP}/fm/fm_lr_dsp.c)
target_include_directories(test_acars_am_chain PRIVATE
    ${FW}/bench/fixtures ${APP}/acars ${APP}/fm ${FW}/components/lakeshark)
ls_add_test(test_vdl2 ${FW}/bench/fixtures/vdl2_gen.c
    ${APP}/vdl2/vdl2.c ${APP}/vdl2/vdl2_burst.c ${APP}/vdl2/vdl2_avlc.c ${APP}/vdl2/vdl2_rs.c)
target_include_directories(test_vdl2 PRIVATE ${FW}/bench/fixtures ${APP}/vdl2)

ls_add_test(test_air_id ${APP}/adsb/ls_air_id.c)
target_include_directories(test_air_id PRIVATE ${FW}/components/lakeshark)

ls_add_test(test_acars ${FW}/bench/fixtures/acars_gen.c
    ${APP}/acars/acars.c ${APP}/acars/acars_msk.c)
target_include_directories(test_acars PRIVATE ${FW}/bench/fixtures ${APP}/acars)

# FM glass displays the real DSP squelch threshold, including on the host.
target_sources(lssim PRIVATE ${APP}/fm/fm_dsp.c)
# The FM screen's HF rows, band picker and scope read the HF settings module.
target_sources(lssim PRIVATE ${APP}/fm/fm_hf.c)
# RADIO, the RX HEAD's screen (CONFIG_LS_RX_HEAD), over FM's real plugins.
target_sources(lssim PRIVATE ${FW}/components/apps/tui/screens/main/scr_radio.c
    ${FW}/components/apps/tui/rx_panels/ls_rx_panels.c ${FW}/components/apps/tui/rx_panels/rx_exp.c
    ${FW}/components/lakeshark/rx/ls_rx_front.c ${FW}/components/lakeshark/rx/rx_voice.c
    ${APP}/fm/fm_lr_dsp.c)
target_include_directories(lssim PRIVATE ${FW}/components/lakeshark/rx)
set_source_files_properties(${FW}/components/apps/tui/screens/main/scr_radio.c tools/lssim.c
    tools/lssim_state.c PROPERTIES COMPILE_DEFINITIONS CONFIG_LS_RX_HEAD=1)
target_sources(test_tui_screens PRIVATE ${APP}/fm/fm_hf.c ${APP}/fm/fm_spectrum.c
    ${FW}/components/lakeshark/dsp/spectrum.c)
# FREQS: the library screen, its store, TUNE and the scanner hand-off.
set(LS_FREQS_SRCS
    ${FW}/components/apps/tui/screens/ext/scr_freqs.c
    ${FW}/components/apps/tui/screens/ext/scr_freqs_desk.c
    ${FW}/components/apps/tui/ls_freqs.c
    ${FW}/components/apps/tui/ls_freqs_desk.c
    ${FW}/components/apps/tui/ls_deskui.c
    ${FW}/components/apps/tui/ls_freqs_run.c
    ${FW}/components/apps/tui/ls_freqs_learned.c
    ${FW}/components/lakeshark/core/ls_chandb.c
    ${FW}/components/lakeshark/core/scan_import.c
    shims/freqs_scan_import_fake.c)
target_sources(lssim PRIVATE ${LS_FREQS_SRCS})
target_sources(test_tui_screens PRIVATE ${LS_FREQS_SRCS})
# The other apps laid out for a desk window: each is its screen's own file
# beside it, and the part with no drawing in it, which has its own test.
set(LS_DESK_APP_SRCS
    ${FW}/components/apps/tui/screens/main/scr_adsb_desk.c
    ${FW}/components/apps/tui/ls_adsb_desk.c
    ${FW}/components/apps/tui/screens/ext/scr_journal_desk.c
    ${FW}/components/apps/tui/ls_journal_desk.c)
target_sources(lssim PRIVATE ${LS_DESK_APP_SRCS}
    ${FW}/components/apps/tui/screens/ext/scr_mesh_desk.c
    ${FW}/components/apps/tui/ls_mesh_desk.c
    ${FW}/components/apps/tui/screens/main/scr_p25_desk.c
    ${FW}/components/apps/tui/ls_p25_desk.c)
ls_add_test(test_p25_desk ${FW}/components/apps/tui/ls_p25_desk.c ${APP}/p25/p25_tg_observed.c ${APP}/p25/p25_lcw.c)
target_include_directories(test_p25_desk PRIVATE ${FW}/components/apps/tui ${APP}/p25 ${FW}/bench/shims)
add_test(NAME test_p25_desk_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_p25_desk_ui.py $<TARGET_FILE:lssim>)
ls_add_test(test_journal_desk ${FW}/components/apps/tui/ls_journal_desk.c)
target_include_directories(test_journal_desk PRIVATE ${FW}/components/apps/tui)
add_test(NAME test_journal_desk_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_journal_desk_ui.py $<TARGET_FILE:lssim>)
add_test(NAME test_desk_menus COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_desk_menus.py $<TARGET_FILE:lssim>)
add_test(NAME test_wardrive_desk_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wardrive_desk_ui.py $<TARGET_FILE:lssim>)
add_test(NAME test_diag_desk_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_diag_desk_ui.py $<TARGET_FILE:lssim>)
target_sources(test_tui_screens PRIVATE ${LS_DESK_APP_SRCS})
ls_add_test(test_adsb_desk ${FW}/components/apps/tui/ls_adsb_desk.c)
target_include_directories(test_adsb_desk PRIVATE ${FW}/components/apps/tui)
add_test(NAME test_adsb_replay_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_adsb_replay_ui.py $<TARGET_FILE:lssim> $<TARGET_FILE:test_air_log>)
add_test(NAME test_adsb_handheld_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_adsb_handheld_ui.py $<TARGET_FILE:lssim>)
add_test(NAME test_adsb_desk_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_adsb_desk_ui.py $<TARGET_FILE:lssim>)
ls_add_test(test_mesh_desk ${FW}/components/apps/tui/ls_mesh_desk.c)
target_include_directories(test_mesh_desk PRIVATE ${FW}/bench/shims ${FW}/components/apps/tui
    ${FW}/components/meshcore)
add_test(NAME test_mesh_desk_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mesh_desk_ui.py $<TARGET_FILE:lssim>)
target_compile_definitions(test_tui_screens PRIVATE LSSIM_FREQS_DIR="${FW}/bench/fixtures/freqs_test")

add_test(NAME test_fm_vfo_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fm_vfo_ui.py $<TARGET_FILE:lssim>)
# FREQS in a desk window, by mouse and keyboard, at three window sizes.
add_test(NAME test_freqs_desk_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_freqs_desk_ui.py $<TARGET_FILE:lssim>
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/freqs_test)

# Count shared scan dispatch without replacing the scanner fixture's behavior.
foreach(tune_action next skip hold stop)
    target_link_options(test_tui_p25_screen PRIVATE "-Wl,--wrap=scan_engine_${tune_action}")
endforeach()
add_test(NAME test_p25_vfo_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_p25_vfo_ui.py $<TARGET_FILE:lssim>)

# EXT_RAM_BSS_ATTR is zeroed at boot on the board; an initializer there is silently lost.
add_test(NAME test_ext_ram_bss_no_init COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ext_ram_bss_no_init.py ${FW})

# Drone Watch: real evidence engine and passive RID with fake RF/session feeds.
ls_add_test(test_drone_watch
    ${FW}/app-sdk/lib/lap_wide.c ${FW}/app-sdk/lib/lap_wide_sweep.c
    ${FW}/components/apps/tui/ls_dronelink.c
    ${FW}/components/apps/tui/ls_rid.c
    ${FW}/components/lakeshark/core/settings_schema.c)
target_include_directories(test_drone_watch PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${FW}/components/meshcore)
target_compile_definitions(test_drone_watch PRIVATE
    DRONE_DEFAULTS="${FW}/data/drone-watch/defaults.json")

target_sources(test_drone_watch PRIVATE ${FW}/components/apps/tui/ls_df.c)
target_compile_options(test_drone_watch PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_drone_watch PRIVATE -Wl,--gc-sections)

# The same worker and rules in a made-up busy air: false alarms and drones found.
ls_add_test(test_drone_false
    ${FW}/app-sdk/lib/lap_wide.c ${FW}/app-sdk/lib/lap_wide_sweep.c
    ${FW}/components/apps/tui/ls_dronelink.c
    ${FW}/components/apps/tui/ls_rid.c
    ${FW}/components/apps/tui/ls_df.c
    ${FW}/components/lakeshark/radio/lr_link_detect.c
    ${FW}/components/lakeshark/radio/lr_reader_detect.c
    ${FW}/components/lakeshark/core/settings_schema.c)
target_include_directories(test_drone_false PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/board ${FW}/components/meshcore)
target_compile_definitions(test_drone_false PRIVATE
    DRONE_DEFAULTS="${FW}/data/drone-watch/defaults.json")
target_compile_options(test_drone_false PRIVATE -O2 -ffunction-sections -fdata-sections)
target_link_options(test_drone_false PRIVATE -Wl,--gc-sections)

ls_add_test(test_drone_watch_find)
target_include_directories(test_drone_watch_find PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark)
target_compile_options(test_drone_watch_find PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_drone_watch_find PRIVATE -Wl,--gc-sections)
set_source_files_properties(tests/test_drone_watch_find.c
    PROPERTIES COMPILE_OPTIONS "-fwhole-program")
add_library(drone_watch_firmware_compile OBJECT ${FW}/components/apps/tui/ls_drone_watch.c)
target_include_directories(drone_watch_firmware_compile PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${FW}/components/meshcore)
target_compile_definitions(drone_watch_firmware_compile PRIVATE ESP_PLATFORM=1)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_drone_watch_settings COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_drone_watch_settings.py")
endif()
# Backend-only notification synthesis, persistence and worker dispatch.
ls_add_test(test_notification_sound
    ${FW}/components/lakeshark/audio/notification_tone.c
    ${FW}/components/lakeshark/core/settings_schema.c
    ${FW}/components/lakeshark/core/home_widget_pref.c

    ${FW}/components/lakeshark/core/p25_demod_pref_cache.c)
target_include_directories(test_notification_sound PRIVATE
    tests/set_shims ${FW}/components/lakeshark/core ${FW}/components/lakeshark/board)
target_compile_definitions(test_notification_sound PRIVATE
    NOTIFICATION_DEFAULTS="${FW}/data/audio/notification.json")
set_source_files_properties(tests/test_notification_sound.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")
target_compile_options(test_notification_sound PRIVATE -O2 -ffunction-sections -fdata-sections)
target_link_options(test_notification_sound PRIVATE -Wl,--gc-sections)

# P25 state packs: firmware rules shared by production and tests.
ls_add_test(test_p25_pack ${APP}/p25/p25_pack.c ${APP}/p25/p25_profile.c
    ${APP}/p25/p25_geo.c ${APP}/p25/p25_cqpsk_controls.c
    ${FW}/components/lakeshark/core/ls_ota_core.c)
add_executable(p25pack_validate p25pack/validate.c ${APP}/p25/p25_pack.c
    ${APP}/p25/p25_profile.c ${APP}/p25/p25_cqpsk_controls.c
    ${FW}/components/lakeshark/core/ls_ota_core.c)
target_link_libraries(p25pack_validate ls_harness m)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME test_observation_catalog COMMAND ${Python3_EXECUTABLE} -B
        ${FW}/bench/tests/test_observation_catalog.py)
    set(P25PACK_PYTHON_EXECUTABLE "${Python3_EXECUTABLE}" CACHE FILEPATH
        "Python interpreter with cryptography for the P25 publisher tests")
    add_test(NAME test_p25pack_tools COMMAND ${P25PACK_PYTHON_EXECUTABLE} -B
        ${FW}/bench/tests/test_p25pack_tools.py $<TARGET_FILE:p25pack_validate>
        ${FW}/bench/build-p25gps-evidence)
endif()

ls_add_test(test_p25_sites_runtime ${APP}/p25/p25_pack.c ${APP}/p25/p25_profile.c
    ${APP}/p25/p25_geo.c ${APP}/p25/p25_cqpsk_controls.c
    ${FW}/components/lakeshark/core/ls_ota_core.c)
target_include_directories(test_p25_sites_runtime BEFORE PRIVATE ${FW}/bench/p25pack/shims)
ls_add_test(test_p25_packs_runtime ${APP}/p25/p25_pack.c ${APP}/p25/p25_profile.c
    ${APP}/p25/p25_cqpsk_controls.c ${FW}/components/lakeshark/core/ls_ota_core.c
    ${FW}/components/apps/tui/ls_value.c ${FW}/components/apps/tui/ls_action.c)
target_include_directories(test_p25_packs_runtime BEFORE PRIVATE ${FW}/bench/p25pack/shims
    ${FW}/components/apps/tui ${FW}/components/apps)
add_library(p25_program_adapter_check OBJECT ${APP}/p25/p25_program_sd.c)
target_include_directories(p25_program_adapter_check BEFORE PRIVATE ${FW}/bench/p25pack/shims
    ${FW}/components/lakeshark/core)

target_include_directories(test_p25_packs_runtime PRIVATE ${FW}/components/lakeshark)
target_compile_definitions(test_p25_packs_runtime PRIVATE
    TEST_PACK_EVIDENCE_DIR="${FW}/bench/build-p25gps-evidence")

# The file hotspot's per-board password (main/ls_wifi_ap_pass.h).
ls_add_test(test_wifi_ap_pass)
target_include_directories(test_wifi_ap_pass PRIVATE ${FW}/main)

if(TARGET lssim AND TARGET test_cartocore_cells)
  add_test(NAME test_maps_states COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_maps_states.py" "$<TARGET_FILE:lssim>"
    "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
  set_tests_properties(test_maps_states PROPERTIES FIXTURES_REQUIRED carto_cells_inputs)
  add_test(NAME test_maps_world COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_maps_world.py" "$<TARGET_FILE:lssim>"
    "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
  set_tests_properties(test_maps_world PROPERTIES FIXTURES_REQUIRED carto_cells_inputs)
  set_tests_properties(test_maps_states test_maps_world PROPERTIES RESOURCE_LOCK carto_cells_fixture_dir)
endif()

if(TARGET lssim)
  add_test(NAME test_maps_outlines COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_maps_outlines.py" "$<TARGET_FILE:lssim>"
    "${CMAKE_CURRENT_BINARY_DIR}/cells-fixture")
endif()

# The US map builder lives in the CartoCore repository: set CARTOCORE_DIR to run its test.
set(LS_MAP_BUILDER "$ENV{CARTOCORE_DIR}/tools/build_us.py")
if(NOT EXISTS "${LS_MAP_BUILDER}" AND LS_INPUT_LS_MAP_BUILDER)
    set(LS_MAP_BUILDER "${LS_INPUT_LS_MAP_BUILDER}")
endif()
if(EXISTS "${LS_MAP_BUILDER}")
  add_test(NAME test_maps_outlines_builder COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_maps_outlines_builder.py"
    "${LS_MAP_BUILDER}" "${CMAKE_CURRENT_BINARY_DIR}")
else()
  ls_left_out(test_maps_outlines_builder "no map builder (build_us.py: CARTOCORE_DIR or LS_MAP_BUILDER)")
endif()

# Native SD apps: only these targets are needed for the backend bench.
set(LAP_TUI ${FW}/components/apps/tui)
# Loader tests define ESP_PLATFORM, but sightings still use the host backend.
set_source_files_properties(${LAP_TUI}/ls_seen.c PROPERTIES COMPILE_OPTIONS "-UESP_PLATFORM")
set(LAP_BUILD_TOOL "${FW}/app-sdk/lap.py" CACHE FILEPATH "LAP fixture builder (defaults to SDK tooling)")
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/lap-probe.lap
    COMMAND ${Python3_EXECUTABLE} ${LAP_BUILD_TOOL} build ${FW}/bench/fixtures/lap -o ${CMAKE_CURRENT_BINARY_DIR}/lap-probe.lap
    DEPENDS ${LAP_BUILD_TOOL} ${FW}/app-sdk/lap.py ${FW}/app-sdk/exports.txt ${FW}/app-sdk/include/lakeshark_app.h ${FW}/bench/fixtures/lap/probe.c)
add_custom_target(lap_fixture DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/lap-probe.lap)
add_executable(test_lap_manifest tests/test_lap_manifest.c ${LAP_TUI}/ls_lap_manifest.c ${LAP_TUI}/ls_lap_signature.c ${LAP_TUI}/ls_lap.c)
target_include_directories(test_lap_manifest PRIVATE ${LAP_TUI})
add_dependencies(test_lap_manifest lap_fixture)
add_test(NAME test_lap_manifest COMMAND test_lap_manifest ${CMAKE_CURRENT_BINARY_DIR}/lap-probe.lap)
add_executable(lap_inspect tests/lap_inspect.c ${LAP_TUI}/ls_lap_manifest.c)
target_include_directories(lap_inspect PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
add_executable(test_lap_transfer tests/test_lap_transfer.c ${LAP_TUI}/ls_lap_transfer.c ${LAP_TUI}/ls_lap_manifest.c ${FW}/components/lakeshark/core/ls_base64.c)
target_include_directories(test_lap_transfer PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
add_test(NAME test_lap_transfer COMMAND test_lap_transfer)
add_executable(test_lap_api tests/test_lap_api.c ${LAP_TUI}/ls_lap_api.c ${LAP_TUI}/ls_lap_sys.c ${LAP_TUI}/ls_bearing.c ${LAP_TUI}/ls_df.c ${LAP_TUI}/ls_df_fit.c ${LAP_TUI}/ls_lap_net.c ${LAP_TUI}/ls_lap_manifest.c ${LAP_TUI}/ls_lap_storage.c ${LAP_TUI}/ls_glyph.c shims/lap_tui_core.c shims/screen_full_stub.c)
target_include_directories(test_lap_api PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_api m)
target_compile_definitions(test_lap_api PRIVATE LS_LAP_SD_ROOT="lap-sd")
add_test(NAME test_lap_api COMMAND test_lap_api)
# Its root-directory listing must not include other tests' SD fixtures.
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/lap-api-test)
set_tests_properties(test_lap_api PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/lap-api-test)

# Optional SDK checkout location, used only by the new LAP signature test.
set(LAP_MBEDTLS_DIR "" CACHE PATH "Mbed TLS source root for the LAP host verifier")
if(NOT LAP_MBEDTLS_DIR AND EXISTS "${CC_MBED}/library/ecdsa.c")
    # The copy in the ESP-IDF, which the map's SHA-256 above is built from.
    set(LAP_MBEDTLS_DIR "${CC_MBED}")
endif()
if(LAP_MBEDTLS_DIR)
    file(GLOB LAP_MBED_SOURCES ${LAP_MBEDTLS_DIR}/library/*.c)
    add_library(lap_mbedtls STATIC ${LAP_MBED_SOURCES})
    target_include_directories(lap_mbedtls PUBLIC ${LAP_MBEDTLS_DIR}/include ${FW}/bench/fixtures)
    target_compile_definitions(lap_mbedtls PUBLIC MBEDTLS_CONFIG_FILE="lap_mbedtls_config.h")
    add_executable(lap_verify tests/lap_verify.c ${LAP_TUI}/ls_lap_manifest.c ${LAP_TUI}/ls_lap_signature.c ${FW}/components/lakeshark/core/ls_signature.c)
    target_include_directories(lap_verify PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
    target_link_libraries(lap_verify lap_mbedtls)
endif()
# In parts, side by side: each builds with the real compiler and has a folder of its own.
foreach(part exports cross_check relocations_and_compiler_helpers network_capability_and_example pin_roles_from_app_json signing private_key_policy)
    add_test(NAME test_lap_sdk_${part} COMMAND ${Python3_EXECUTABLE} ${FW}/bench/tests/test_lap_sdk.py $<TARGET_FILE:lap_inspect>
        $<$<TARGET_EXISTS:lap_verify>:$<TARGET_FILE:lap_verify>> NativeSDK.test_${part} COMMAND_EXPAND_LISTS)
endforeach()

if(LS_SANITIZE AND CMAKE_C_COMPILER_ID MATCHES "Clang")
    # Stock MinGW clang accepts UBSan at link time without shipping its runtime.
    # These new targets trap on UB, so instrumentation never silently goes unused.
    foreach(lap_test test_lap_manifest test_lap_api test_lap_transfer lap_inspect)
        target_compile_options(${lap_test} PRIVATE -fsanitize-trap=undefined)
    endforeach()
endif()

if(LAP_MBEDTLS_DIR)
    add_executable(test_lap_host tests/test_lap_host.c ${LAP_TUI}/ls_lap_api.c ${LAP_TUI}/ls_lap_sys.c ${LAP_TUI}/ls_bearing.c ${LAP_TUI}/ls_df.c ${LAP_TUI}/ls_df_fit.c ${LAP_TUI}/ls_lap_net.c ${LAP_TUI}/ls_lap_manifest.c ${LAP_TUI}/ls_lap_signature.c ${LAP_TUI}/ls_lap_storage.c ${LAP_TUI}/ls_app.c ${LAP_TUI}/ls_glyph.c shims/lap_tui_core.c ${FW}/components/lakeshark/core/ls_signature.c)
    target_include_directories(test_lap_host BEFORE PRIVATE ${FW}/bench/shims/lap ${LAP_TUI} ${FW}/components/lakeshark)
    target_compile_definitions(test_lap_host PRIVATE ESP_PLATFORM=1 LS_LAP_HOST_TEST=1)
    target_compile_options(test_lap_host PRIVATE -falign-functions=2)
    target_link_libraries(test_lap_host lap_mbedtls m)
    add_dependencies(test_lap_host lap_fixture)
    add_test(NAME test_lap_host COMMAND test_lap_host ${CMAKE_CURRENT_BINARY_DIR}/lap-probe.lap)
    # API 2.1: background services through the same loader and adapters.
    add_executable(test_lap_service tests/test_lap_service.c ${LAP_TUI}/ls_lap_api.c ${LAP_TUI}/ls_lap_sys.c ${LAP_TUI}/ls_bearing.c ${LAP_TUI}/ls_df.c ${LAP_TUI}/ls_df_fit.c ${LAP_TUI}/ls_lap_net.c ${LAP_TUI}/ls_lap_manifest.c ${LAP_TUI}/ls_lap_signature.c ${LAP_TUI}/ls_lap_storage.c ${LAP_TUI}/ls_app.c ${LAP_TUI}/ls_glyph.c shims/lap_tui_core.c ${FW}/components/lakeshark/core/ls_signature.c)
    target_include_directories(test_lap_service BEFORE PRIVATE ${FW}/bench/shims/lap ${LAP_TUI} ${FW}/components/lakeshark)
    target_compile_definitions(test_lap_service PRIVATE ESP_PLATFORM=1 LS_LAP_HOST_TEST=1)
    target_compile_options(test_lap_service PRIVATE -falign-functions=2)
    target_link_libraries(test_lap_service lap_mbedtls m)
    add_dependencies(test_lap_service lap_fixture)
    add_test(NAME test_lap_service COMMAND test_lap_service ${CMAKE_CURRENT_BINARY_DIR}/lap-probe.lap)
else()
    foreach(t lap_host lap_service)
        ls_left_out(test_${t} "no Mbed TLS sources (LAP_MBEDTLS_DIR)")
    endforeach()
endif()

target_sources(lssim PRIVATE ${LAP_TUI}/ls_lap.c shims/ls_lap_screen.c shims/ls_lap_hot.c shims/ls_lap_air.c)
# STORE: the screen and its backend over bench/fixtures/store
target_sources(lssim PRIVATE ${LAP_TUI}/ls_store.c ${LAP_TUI}/screens/ext/scr_store.c shims/ls_store_host.c)
set_source_files_properties(shims/ls_store_host.c PROPERTIES COMPILE_DEFINITIONS LS_STORE_FIXTURES="${FW}/bench/fixtures/store")
target_sources(lssim PRIVATE ${APP}/adsb/adsb_demo.c)
# The API resolver references ADS-B for every app, including non-radio test apps.
target_sources(test_lap_api PRIVATE ${APP}/adsb/adsb_state.c ${APP}/adsb/adsb_demo.c)
target_sources(test_lap_api PRIVATE shims/lap_adsb_time.c)
if(TARGET test_lap_host)
    target_sources(test_lap_host PRIVATE ${APP}/adsb/adsb_state.c ${APP}/adsb/adsb_demo.c)
    target_sources(test_lap_service PRIVATE ${APP}/adsb/adsb_state.c ${APP}/adsb/adsb_demo.c)
endif()
# The example apps, compiled for the host into lssim's APP screen so their
# frames can be looked at (LAPSIM=<id>; see shims/ls_lap_screen.c). Each
# app's lap_main and lap_app are renamed so they can sit side by side.
# LAPSIM_EXTRA_APPS: more app folders anywhere on disk (absolute paths, ';'
# between), compiled in the same way; app-sdk/lsdk.py sets it for `lsdk sim`
# and LakeShark Studio. One of these wins over an example of the same name.
set(LAPSIM_EXTRA_APPS "$ENV{LAPSIM_EXTRA_APPS}" CACHE STRING "Extra app folders for lssim's APP screen (lsdk sim)")
file(GLOB LAPSIM_APP_DIRS LIST_DIRECTORIES true ${FW}/app-sdk/apps/*)
set(LAPSIM_EXTRA_NAMES "")
foreach(dir ${LAPSIM_EXTRA_APPS})
    get_filename_component(app ${dir} NAME)
    list(APPEND LAPSIM_EXTRA_NAMES ${app})
endforeach()
set(LAPSIM_TABLE "")
set(LAPSIM_DECLS "")
set(LAPSIM_COUNT 0)
foreach(dir ${LAPSIM_APP_DIRS} ${LAPSIM_EXTRA_APPS})
    if(IS_DIRECTORY ${dir})
        get_filename_component(app ${dir} NAME)
        list(FIND LAPSIM_EXTRA_NAMES ${app} extra_at)
        list(FIND LAPSIM_EXTRA_APPS ${dir} is_extra)
        if(extra_at GREATER -1 AND is_extra EQUAL -1)
            continue()                       # an extra folder of this name replaces the example
        endif()
        string(MAKE_C_IDENTIFIER ${app} sym)
        file(GLOB app_src CONFIGURE_DEPENDS ${dir}/*.c)
        file(GLOB_RECURSE app_nested CONFIGURE_DEPENDS ${dir}/src/*.c)
        list(APPEND app_src ${app_nested})
        set_source_files_properties(${app_src} PROPERTIES INCLUDE_DIRECTORIES "${dir}" COMPILE_OPTIONS "-include;${FW}/app-sdk/tools/sim_alloc.h")
        target_sources(lssim PRIVATE ${app_src})
        set_source_files_properties(${app_src} PROPERTIES COMPILE_DEFINITIONS
            "lap_main=lap_main_${sym};lap_app=lap_app_${sym};lap_icon_px=lap_icon_px_${sym};LAP_ICON_PX_ATTR=__attribute__((used))")
        set(icon "0")                        # LAP_ICON_PX is optional
        foreach(f ${app_src})
            file(READ ${f} txt)
            string(FIND "${txt}" "LAP_ICON_PX(" at)
            if(at GREATER -1)
                set(icon "&lap_icon_px_${sym}")
            endif()
        endforeach()
        string(APPEND LAPSIM_DECLS "const lap_app_t *lap_main_${sym}(void);
")
        if(NOT icon STREQUAL "0")
            string(APPEND LAPSIM_DECLS "extern const lap_icon_px_t lap_icon_px_${sym};
")
        endif()
        string(APPEND LAPSIM_TABLE "    {\"${app}\", lap_main_${sym}, ${icon}},
")
        math(EXPR LAPSIM_COUNT "${LAPSIM_COUNT} + 1")
    endif()
endforeach()
# Host evidence only: exercise lap3d through real lap_dots and the cell renderer.
target_sources(lssim PRIVATE fixtures/lap3d_preview.c)
string(APPEND LAPSIM_DECLS "const lap_app_t *lap_main_lap3d(void);\nextern const lap_icon_px_t lap_icon_px_lap3d;\n")
string(APPEND LAPSIM_TABLE "    {\"lap3d\", lap_main_lap3d, &lap_icon_px_lap3d},\n")
math(EXPR LAPSIM_COUNT "${LAPSIM_COUNT} + 1")
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/lapsim_apps.c CONTENT
"#include \"lakeshark_app.h\"
${LAPSIM_DECLS}typedef struct { const char *id; const lap_app_t *(*main)(void); const lap_icon_px_t *icon; } lapsim_app_t;
const lapsim_app_t lapsim_apps[] = {
${LAPSIM_TABLE}    {0, 0, 0}};
const int lapsim_app_count = ${LAPSIM_COUNT};
")
target_sources(lssim PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/lapsim_apps.c ${LAP_TUI}/ls_lap_api.c ${LAP_TUI}/ls_lap_sys.c ${LAP_TUI}/ls_lap_net.c ${LAP_TUI}/ls_lap_storage.c ${LAP_TUI}/ls_lap_manifest.c)
target_include_directories(lssim PRIVATE ${FW}/app-sdk/include)

# PINS as the M5 CoreP4X has it: that board's own pins, and WIRING beside ROLES.
# Off by default; every other screen stays the T-Display's.
option(LSSIM_P4X_PINS "PINS with the M5 CoreP4X's pin table" OFF)
if(LSSIM_P4X_PINS)
    set(P4X_PINS_SRCS ${LAP_TUI}/screens/ext/scr_pins.c ${LAP_TUI}/screens/ext/scr_upins.c
        ${FW}/components/lakeshark/board/ls_pins.c ${FW}/components/lakeshark/board/ls_upin.c)
    target_sources(lssim PRIVATE ${LAP_TUI}/screens/ext/scr_pins.c)
    set_source_files_properties(${P4X_PINS_SRCS} PROPERTIES
        COMPILE_OPTIONS "-UCONFIG_LS_BOARD_T_DISPLAY_P4;-DCONFIG_LS_BOARD_M5_COREP4X=1")
endif()

# Desktop release host: app DLLs import the same public API as board apps.
# The library examples load DLLs on Windows. lsdk sim sets its own mode.
option(LSSIM_DYNAMIC_APPS "Export the app API for Desktop app DLLs" ${WIN32})
if(WIN32 AND LSSIM_DYNAMIC_APPS)
    set_target_properties(lssim PROPERTIES ENABLE_EXPORTS ON)
    file(STRINGS ${FW}/app-sdk/exports.txt LSSIM_EXPORTS REGEX "^(lap_|l3_)")
    list(FILTER LSSIM_EXPORTS INCLUDE REGEX "^[A-Za-z_][A-Za-z_0-9]*$")
    string(JOIN "\n" LSSIM_EXPORT_TEXT ${LSSIM_EXPORTS})
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/lssim.def "EXPORTS\n${LSSIM_EXPORT_TEXT}\nls_lap_malloc\nls_lap_calloc\nls_lap_realloc\nls_lap_free\n")
    set_property(TARGET lssim APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/lssim.def)
    target_link_options(lssim PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/lssim.def")
    set_source_files_properties(shims/ls_lap_screen.c shims/ls_lap_hot.c PROPERTIES COMPILE_DEFINITIONS LSSIM_DYNAMIC_APPS=1)
endif()

# Shared receiver assessment and bounded read-only observation receipts.
target_sources(test_tui_screens PRIVATE ${FW}/components/lakeshark/radio/receiver_diagnostics.c)
target_sources(lssim PRIVATE ${FW}/components/lakeshark/radio/receiver_diagnostics.c)
target_compile_definitions(test_tui_screens PRIVATE LS_RECEIVER_DIAG_STUB=1)
target_compile_definitions(lssim PRIVATE LS_RECEIVER_DIAG_STUB=1)
ls_add_test(test_iq_observation ${FW}/components/lakeshark/radio/iq_observation.c)
ls_add_test(test_iq_mission ${FW}/components/lakeshark/radio/iq_mission.c
    ${FW}/components/lakeshark/radio/iq_observation.c)
ls_add_test(test_observation_export
    ${FW}/components/apps/tui/ls_observation_export.c
    ${FW}/components/lakeshark/radio/iq_mission.c
    ${FW}/components/lakeshark/radio/iq_observation.c)
target_include_directories(test_observation_export PRIVATE ${FW}/components/apps/tui)
target_link_options(test_observation_export PRIVATE -Wl,--wrap=calloc -Wl,--wrap=esp_timer_get_time)
target_sources(test_fm_lr_runtime PRIVATE ${FW}/components/lakeshark/radio/iq_observation.c
    ${FW}/components/lakeshark/radio/iq_mission.c)
add_executable(test_lap_registry tests/test_lap_registry.c ${LAP_TUI}/ls_app.c)
target_include_directories(test_lap_registry PRIVATE ${LAP_TUI})
add_test(NAME test_lap_registry COMMAND test_lap_registry)

add_executable(test_lap_crumb tests/test_lap_crumb.c)
target_include_directories(test_lap_crumb BEFORE PRIVATE ${FW}/bench/shims/lap ${FW}/components/lakeshark/core)
add_test(NAME test_lap_crumb COMMAND test_lap_crumb)

add_executable(test_coredump_fit tests/test_coredump_fit.c)
target_include_directories(test_coredump_fit BEFORE PRIVATE ${FW}/bench/shims/coredump)
add_test(NAME test_coredump_fit COMMAND test_coredump_fit)

add_executable(test_ls_random tests/test_ls_random.c)
target_include_directories(test_ls_random BEFORE PRIVATE ${FW}/bench/shims/random ${FW}/components/lakeshark/core)
target_link_libraries(test_ls_random pthread)
add_test(NAME test_ls_random COMMAND test_ls_random)
add_executable(test_vfprintf tests/test_vfprintf.c)
add_test(NAME test_vfprintf COMMAND test_vfprintf)

# Firmware dot engine, shared verbatim by lssim, its targeted test and benchmark.
file(GLOB LAP3D_SRCS CONFIGURE_DEPENDS ${LAP_TUI}/lap3d/*.c)
add_library(lap3d_host STATIC ${LAP3D_SRCS})
target_compile_options(lap3d_host PRIVATE -O2 -fstack-usage -Wdouble-promotion -Werror)
target_link_libraries(lssim lap3d_host)
target_link_libraries(test_lap_api lap3d_host)

# App API tests on the real app cache and receiver state, no drawing.
set(LAP_API_TEST_SOURCES
    ${LAP_TUI}/ls_lap_api.c ${LAP_TUI}/ls_lap_sys.c ${LAP_TUI}/ls_bearing.c ${LAP_TUI}/ls_df.c ${LAP_TUI}/ls_df_fit.c ${LAP_TUI}/ls_lap_net.c
    ${LAP_TUI}/ls_lap_manifest.c ${LAP_TUI}/ls_lap_storage.c ${LAP_TUI}/ls_glyph.c
    shims/lap_tui_core.c shims/lap_adsb_time.c fixtures/carrier_io.c
    ${APP}/adsb/adsb_state.c ${APP}/adsb/adsb_demo.c)
add_executable(test_lap_aircraft tests/test_lap_aircraft.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_aircraft PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_aircraft lap3d_host m)
add_test(NAME test_lap_aircraft COMMAND test_lap_aircraft)
if(TARGET test_lap_host)
    target_link_libraries(test_lap_host lap3d_host)
    target_link_libraries(test_lap_service lap3d_host)
endif()
ls_add_test(test_lap3d shims/lap3d_io.c)
target_include_directories(test_lap3d PRIVATE ${FW}/app-sdk/include ${LAP_TUI}/lap3d)
target_link_libraries(test_lap3d lap3d_host)
target_link_options(test_lap3d PRIVATE -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc)
add_executable(l3bench tools/l3bench.c shims/lap3d_io.c)
target_include_directories(l3bench PRIVATE ${FW}/app-sdk/include)
target_link_libraries(l3bench lap3d_host m)
# PINBALL (store app): production game with the real renderer, and its
# per-stage frame cost with a model of the firmware present.
add_executable(test_pinball tests/test_pinball.c shims/lap3d_io.c)
target_include_directories(test_pinball PRIVATE ${FW}/app-sdk/include)
target_compile_options(test_pinball PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(test_pinball lap3d_host m)
add_test(NAME test_pinball COMMAND test_pinball)

add_executable(test_dice tests/test_dice.c ${FW}/app-sdk/lib/lap_fair.c)
target_include_directories(test_dice PRIVATE ${FW}/app-sdk/include ${FW}/app-sdk/lib)
target_compile_options(test_dice PRIVATE -UNDEBUG)
target_link_libraries(test_dice m)
add_test(NAME test_dice COMMAND test_dice)
add_executable(pinball_perf tools/pinball_perf.c)
target_include_directories(pinball_perf PRIVATE ${FW}/app-sdk/include)
target_compile_options(pinball_perf PRIVATE -O2)
target_link_libraries(pinball_perf lap3d_host m)

add_test(NAME test_lap3d_exports COMMAND ${Python3_EXECUTABLE}
    ${FW}/bench/tests/test_lap3d_exports.py)

# CartoCore L3M1 tiles as a 3D map, rendered by lap3d to PNG (host preview).
add_executable(l3map tools/l3map.c shims/lap3d_io.c)
target_include_directories(l3map PRIVATE ${FW}/app-sdk/include)
target_link_libraries(l3map lap3d_host m)


# The same TCP service on desktop loopback and device.
add_executable(test_lap_net tests/test_lap_net.c ${LAP_TUI}/ls_lap_net.c)
target_include_directories(test_lap_net PRIVATE ${LAP_TUI})
add_test(NAME test_lap_net COMMAND test_lap_net)
add_executable(test_lap_net_dns tests/test_lap_net.c ${LAP_TUI}/ls_lap_net.c)
target_include_directories(test_lap_net_dns PRIVATE ${LAP_TUI})
target_compile_definitions(test_lap_net_dns PRIVATE LS_LAP_NET_TEST_DNS=1)
add_test(NAME test_lap_net_dns COMMAND test_lap_net_dns)
if(WIN32)
  get_property(lap_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(t IN LISTS lap_targets)
    get_target_property(lap_sources ${t} SOURCES)
    if("${lap_sources}" MATCHES "ls_lap_net\\.c")
      target_link_libraries(${t} ws2_32)
    endif()
  endforeach()
endif()
add_library(music_analysis_host STATIC
    ${FW}/components/apps/tui/ls_audio_analysis.c
    ${FW}/components/apps/tui/ls_audio_overview.c
    ${FW}/components/apps/tui/ls_audio_tools.c
    ${APP}/fm/aprs.c ${APP}/fm/fm_tone.c)
target_include_directories(music_analysis_host PUBLIC ${FW}/components/apps/tui)
target_compile_options(music_analysis_host PRIVATE -O2)
target_link_libraries(music_analysis_host PUBLIC music_decode_host)
foreach(music_screen_target test_tui_screens test_tui_router test_tui_p25_screen
        test_tui_render_cost test_tui_render_dump lssim test_tui_music)
    target_link_libraries(${music_screen_target} music_analysis_host)
endforeach()

# Bounded operator RX plans and software-observed, epoch-bound IQ windows.
ls_add_test(test_iq_coverage ${FW}/components/lakeshark/radio/iq_coverage.c)
ls_add_test(test_rx_plan ${FW}/components/lakeshark/radio/rx_plan.c)
ls_add_test(test_rx_plan_console ${FW}/components/apps/tui/ls_rx_plan_console.c
    ${FW}/components/lakeshark/radio/rx_plan.c)
target_include_directories(test_rx_plan_console PRIVATE ${FW}/components/apps/tui)
target_link_options(test_rx_plan_console PRIVATE -Wl,--wrap=calloc)
ls_add_test(test_coverage_export ${FW}/components/apps/tui/ls_coverage_export.c
    ${FW}/components/lakeshark/radio/iq_coverage.c
    ${FW}/components/lakeshark/radio/iq_observation.c)
target_include_directories(test_coverage_export PRIVATE ${FW}/components/apps/tui)
target_link_options(test_coverage_export PRIVATE -Wl,--wrap=calloc)
target_sources(test_fm_lr_runtime PRIVATE ${FW}/components/lakeshark/radio/rx_plan.c
    ${FW}/components/lakeshark/radio/iq_coverage.c
    ${FW}/components/lakeshark/radio/iq_app_control.c
    ${APP}/fm/fm_lifecycle.c)
add_test(NAME test_iq_provenance COMMAND ${Python3_EXECUTABLE} -B
    ${FW}/bench/tests/test_iq_provenance.py)

# API 2.0 for native apps (components/apps/tui/ls_lap_radio.h): radio
# sessions, receiver audio, decoded events, actions and notices. The app API's
# export table names them, so every target that links ls_lap_api.c or
# ls_lap_sys.c links this layer too, with the bench's simulated radio; the FM
# decoders publish what they hear through core/ls_decoded.c.
add_executable(test_lap_radio tests/test_lap_radio.c ${LAP_TUI}/ls_lap_api.c ${LAP_TUI}/ls_lap_sys.c ${LAP_TUI}/ls_bearing.c ${LAP_TUI}/ls_df.c ${LAP_TUI}/ls_df_fit.c
    ${LAP_TUI}/ls_lap_net.c ${LAP_TUI}/ls_lap_manifest.c ${LAP_TUI}/ls_lap_storage.c ${LAP_TUI}/ls_glyph.c
    shims/lap_tui_core.c shims/screen_full_stub.c ${APP}/adsb/adsb_state.c ${APP}/adsb/adsb_demo.c
    shims/lap_adsb_time.c)
target_include_directories(test_lap_radio PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_radio lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_radio PRIVATE LS_LAP_SD_ROOT="lap-sd")
add_test(NAME test_lap_radio COMMAND test_lap_radio ${FW}/bench/fixtures/lap_api13_exports.txt
    ${FW}/app-sdk/exports.txt)
# API 2.1: the board's controls for apps, services and lap_emit. The lap2
# loop below adds the API layer and the recording widget stand-ins.
add_executable(test_lap_kit tests/test_lap_kit.c ${LAP_TUI}/ls_lap_api.c ${LAP_TUI}/ls_lap_sys.c ${LAP_TUI}/ls_bearing.c ${LAP_TUI}/ls_df.c ${LAP_TUI}/ls_df_fit.c
    ${LAP_TUI}/ls_lap_net.c ${LAP_TUI}/ls_lap_manifest.c ${LAP_TUI}/ls_lap_storage.c ${LAP_TUI}/ls_glyph.c
    shims/lap_tui_core.c shims/screen_full_stub.c ${APP}/adsb/adsb_state.c ${APP}/adsb/adsb_demo.c
    shims/lap_adsb_time.c)
target_include_directories(test_lap_kit PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_kit lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_kit PRIVATE LS_LAP_SD_ROOT="lap-sd")
add_test(NAME test_lap_kit COMMAND test_lap_kit ${FW}/bench/fixtures/lap_api13_exports.txt
    ${FW}/bench/fixtures/lap_api20_exports.txt ${FW}/app-sdk/exports.txt ${FW}/app-sdk/include/lakeshark_ui.h)
# API 2.3 contracts over the production runtime, with recording modal widgets.
add_executable(test_lap_radio_io tests/test_lap_radio_io.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_radio_io PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_radio_io lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_radio_io PRIVATE LS_LAP_SD_ROOT="lap-sd-io")
add_test(NAME test_lap_radio_io COMMAND test_lap_radio_io)
add_executable(test_lap_lr210 tests/test_lap_lr210.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_lr210 PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_lr210 lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_lr210 PRIVATE LS_LAP_SD_ROOT="lap-sd-io")
add_test(NAME test_lap_lr210 COMMAND test_lap_lr210)
add_executable(test_lap_iq_tx tests/test_lap_iq_tx.c tests/lap_iq_tx_none.c)
target_include_directories(test_lap_iq_tx PRIVATE ${LAP_TUI} ${FW}/components/lakeshark ${FW}/components/lakeshark/board
    ${FW}/components/lakeshark/core ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/dsp ${FW}/components/lakeshark/nfc
    ${FW}/components/meshcore ${FW}/app-sdk/include)
target_link_libraries(test_lap_iq_tx ls_harness m)
target_compile_definitions(test_lap_iq_tx PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
add_test(NAME test_lap_iq_tx COMMAND test_lap_iq_tx)
add_executable(test_lap_band_sx tests/test_lap_band_sx.c tests/lap_band_sx_none.c)
target_include_directories(test_lap_band_sx PRIVATE ${LAP_TUI} ${FW}/components/lakeshark ${FW}/components/lakeshark/board
    ${FW}/components/lakeshark/core ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/dsp
    ${FW}/components/meshcore ${FW}/app-sdk/include)
target_link_libraries(test_lap_band_sx ls_harness m)
target_compile_definitions(test_lap_band_sx PRIVATE CONFIG_LS_BOARD_T_DISPLAY_P4=1)
add_test(NAME test_lap_band_sx COMMAND test_lap_band_sx)
add_executable(test_lap_mixrf tests/test_lap_mixrf.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_mixrf PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_mixrf lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_mixrf PRIVATE LS_LAP_SD_ROOT="lap-sd-mixrf")
target_compile_options(test_lap_mixrf PRIVATE -UNDEBUG)   # assert is the test
add_test(NAME test_lap_mixrf COMMAND test_lap_mixrf)
add_executable(test_lap_217 tests/test_lap_217.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_217 PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_217 lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_217 PRIVATE LS_LAP_SD_ROOT="lap-sd-217")
target_compile_options(test_lap_217 PRIVATE -UNDEBUG)   # assert is the test
add_test(NAME test_lap_217 COMMAND test_lap_217)
add_executable(test_burst_synth tests/test_burst_synth.c)
target_include_directories(test_burst_synth PRIVATE ${LAP_TUI})
target_link_libraries(test_burst_synth m)
add_test(NAME test_burst_synth COMMAND test_burst_synth)

add_executable(test_sx_ook tests/test_sx_ook.c)
target_include_directories(test_sx_ook PRIVATE ${LAP_TUI})
target_link_libraries(test_sx_ook m)
add_test(NAME test_sx_ook COMMAND test_sx_ook)

foreach(t IN ITEMS test_lap_burst_sdr test_lap_sdr_listen)
  add_executable(${t} tests/${t}.c ${LAP_API_TEST_SOURCES}
      ${LAP_TUI}/ls_lap_sdr.c shims/freertos_shim.c
      ${FW}/components/lakeshark/radio/radio_endpoint.c
      ${FW}/components/lakeshark/radio/iq_app_control.c
      ${FW}/components/lakeshark/radio/hackrf_radio.c)
  target_include_directories(${t} PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
  target_compile_options(${t} PRIVATE -UNDEBUG)
  target_link_options(${t} PRIVATE -Wl,--wrap=ls_lap_burst_hw_start
      -Wl,--wrap=ls_lap_burst_hw_poll -Wl,--wrap=ls_lap_burst_hw_stop -Wl,--wrap=ls_lap_burst_range)
  target_link_libraries(${t} lap3d_host m Threads::Threads $<$<BOOL:${WIN32}>:ws2_32>)
endforeach()
target_link_options(test_lap_sdr_listen PRIVATE -Wl,--wrap=vTaskDelay)
target_link_options(test_lap_burst_sdr PRIVATE -Wl,--wrap=xTaskCreatePinnedToCore)
# routing and metadata test: its 20 ms stream predates the settle window
target_compile_definitions(test_lap_burst_sdr PRIVATE SDR_SETTLE_MS=0u)
foreach(scenario IN ITEMS idle burst ook recovery)
  add_test(NAME test_lap_sdr_listen_${scenario} COMMAND test_lap_sdr_listen ${scenario})
endforeach()
add_test(NAME test_lap_burst_sdr COMMAND test_lap_burst_sdr)

ls_add_test(test_lap_burst_lr_a
    ${LAP_TUI}/ls_lap_burst_lr_a.c ${APP}/p25/lr2021_iq_queue.c)
target_include_directories(test_lap_burst_lr_a PRIVATE ${LAP_TUI})
target_compile_options(test_lap_burst_lr_a PRIVATE -UNDEBUG)

add_executable(test_lap_burst212 tests/test_lap_burst212.c tests/test_lap_burst211_abi.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_burst212 PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_burst212 lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_burst212 PRIVATE LS_LAP_SD_ROOT="lap-sd-burst212")
add_test(NAME test_lap_burst212 COMMAND test_lap_burst212)
add_executable(test_lap_phase1 tests/test_lap_phase1.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_phase1 PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_phase1 lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_phase1 PRIVATE LS_LAP_SD_ROOT="lap-sd-io")
add_test(NAME test_lap_phase1 COMMAND test_lap_phase1)

# Radio RX API 2.4 contract and waveform tests.
add_executable(test_lap_rx24 tests/test_lap_rx24.c ${LAP_API_TEST_SOURCES}
    fixtures/pocsag_gen.c)
target_include_directories(test_lap_rx24 PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_rx24 lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
add_test(NAME test_lap_rx24 COMMAND test_lap_rx24)

# API 2.5 system contracts over the shared runtime.
add_executable(test_lap_system tests/test_lap_system.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_system PRIVATE ${LAP_TUI} ${FW}/components/lakeshark ${FW}/app-sdk/include)
target_link_libraries(test_lap_system lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_system PRIVATE LS_LAP_SD_ROOT="lap-system-sd")
add_test(NAME test_lap_system COMMAND test_lap_system)
# API 2.5: input devices and sensors; same production runtime as Phase 1.
add_executable(test_touch_contacts tests/test_touch_contacts.c ${FW}/components/lakeshark/board/ls_touch.c)
target_include_directories(test_touch_contacts PRIVATE shims ${FW}/components/lakeshark/board)
target_compile_definitions(test_touch_contacts PRIVATE CONFIG_LS_BOARD_P4_NANO=1 CONFIG_LS_PANEL_RUNTIME=1)
target_link_libraries(test_touch_contacts ls_harness m)
add_test(NAME test_touch_contacts COMMAND test_touch_contacts)
add_executable(test_lap_services26 tests/test_lap_services26.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_services26 PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_services26 lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_services26 PRIVATE LS_LAP_SD_ROOT="lap-services26-sd")
add_test(NAME test_lap_services26 COMMAND test_lap_services26)
# Who has the receiver: two apps that run in the background, and RADIOS' STOP.
add_executable(test_radio_holder tests/test_radio_holder.c ${LAP_TUI}/ls_radios_stop.c ${FW}/app-sdk/lib/lap_rxwhy.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_radio_holder PRIVATE ${LS_TUI_APP_INCLUDES} ${LAP_TUI} ${FW}/components/lakeshark ${FW}/app-sdk/lib ${FW}/app-sdk/include)
target_link_libraries(test_radio_holder lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_radio_holder PRIVATE LS_LAP_SD_ROOT="lap-holder-sd" CONFIG_LS_BOARD_T_DISPLAY_P4=1)
target_compile_options(test_radio_holder PRIVATE -UNDEBUG)   # assert is the test
add_test(NAME test_radio_holder COMMAND test_radio_holder)
add_executable(test_lap_services26_nano tests/test_lap_services26.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_services26_nano PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_services26_nano lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_services26_nano PRIVATE CONFIG_LS_LAP_SERVICES_MAX=2 LS_LAP_SD_ROOT="lap-services26-nano-sd")
add_test(NAME test_lap_services26_nano COMMAND test_lap_services26_nano)
add_test(NAME test_lap_services26_examples COMMAND ${Python3_EXECUTABLE} ${FW}/app-sdk/tests/test_services26.py)
set_tests_properties(test_lap_services26_examples PROPERTIES ENVIRONMENT "LS_BENCH_BUILD=${CMAKE_CURRENT_BINARY_DIR}")
set(LSSIM_RASTER_BASELINE "" CACHE FILEPATH "Earlier simulator for the pixel comparison")
if(LSSIM_RASTER_BASELINE)
    add_test(NAME test_tui_key_raster COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tui_key_raster.py"
        "${LSSIM_RASTER_BASELINE}" $<TARGET_FILE:lssim> "${CMAKE_CURRENT_BINARY_DIR}/key-raster")
endif()
if(EXISTS "${FW}/app-sdk/lib/lap_gliders.c")
    add_executable(test_gliders tests/test_gliders.c ${FW}/app-sdk/lib/lap_gliders.c)
    target_include_directories(test_gliders PRIVATE ${FW}/app-sdk/include ${FW}/app-sdk/lib)
    target_compile_options(test_gliders PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    if(NOT MSVC)
        target_link_libraries(test_gliders PRIVATE m)
    endif()
    add_test(NAME test_gliders COMMAND test_gliders)
    if(EXISTS "${FW}/app-sdk/apps/gliders/main.c")
        add_test(NAME test_gliders_sim COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gliders_sim.py"
            $<TARGET_FILE:lssim> "${CMAKE_CURRENT_BINARY_DIR}/gliders")
    endif()
endif()
if(EXISTS "${FW}/app-sdk/lib/lap_meter.c")
    add_executable(test_meter_rx tests/test_meter_rx.c ${FW}/app-sdk/lib/lap_meter.c)
    target_include_directories(test_meter_rx PRIVATE ${FW}/app-sdk/include ${FW}/app-sdk/lib)
    target_compile_options(test_meter_rx PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    add_test(NAME test_meter_rx COMMAND test_meter_rx)
    add_test(NAME test_meters_eu_ui COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_meters_eu_ui.py"
        $<TARGET_FILE:lssim> "${CMAKE_CURRENT_BINARY_DIR}/meters-eu")
endif()
add_test(NAME test_pullup_numpad_paint COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_pullup_numpad_paint.py" $<TARGET_FILE:lssim>)
add_test(NAME test_signal_capture_path COMMAND "${Python3_EXECUTABLE}" "${FW}/app-sdk/tests/test_signal_capture_path.py")
add_test(NAME test_native_capture_routes COMMAND "${Python3_EXECUTABLE}" "${FW}/app-sdk/tests/test_native_capture_routes.py")
set_tests_properties(test_signal_capture_path test_native_capture_routes PROPERTIES ENVIRONMENT "LS_PATH_SIM=$<TARGET_FILE:lssim>")
# API 2.7 capture over lssim: TAP (wide and handheld, heavy traffic) and the
# WIFI WATCH / WIFI SURVEY apps on generated pcapng files.
add_test(NAME test_lap_capture27 COMMAND ${Python3_EXECUTABLE} ${FW}/app-sdk/tests/test_capture27.py)
# Store apps run on a 12 KB worker stack: no app function may take over half of it (BLE EXPLORER 2.2 save).
add_test(NAME test_lap_app_stack_frames COMMAND ${Python3_EXECUTABLE} ${FW}/app-sdk/tests/test_app_stack_frames.py)
add_test(NAME test_lap_wifi_apps COMMAND ${Python3_EXECUTABLE} ${FW}/app-sdk/tests/test_wifi_apps.py)
set_tests_properties(test_lap_capture27 test_lap_wifi_apps PROPERTIES ENVIRONMENT "LS_BENCH_BUILD=${CMAKE_CURRENT_BINARY_DIR}")

# API 2.16: lap_cell_* over made-up cells, the board's own book and band table.
add_executable(test_lap_cell tests/test_lap_cell.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_cell PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_cell lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
add_test(NAME test_lap_cell COMMAND test_lap_cell)

# API 2.18: lap_hear_* and lap_heard over made-up senders, who may listen when,
# and the module coming late.
add_executable(test_lap_heard tests/test_lap_heard.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_heard PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_heard lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
add_test(NAME test_lap_heard COMMAND test_lap_heard)

# API 2.21: lap_range_*, the distance to a made-up other board.
add_executable(test_lap_range tests/test_lap_range.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_range PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_range lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
add_test(NAME test_lap_range COMMAND test_lap_range)

add_executable(test_lap_sensors tests/test_lap_sensors.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_sensors PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_sensors lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(test_lap_sensors PRIVATE LS_LAP_SD_ROOT="sensor-sd")
add_test(NAME test_lap_sensors COMMAND test_lap_sensors)

add_library(lap_jpeg_host STATIC shims/ls_lap_jpeg_sim.c ${CC_MEDIA_SRCS} ${CC_ROOT}/src/media/stream.c ${CC_INFLATE_SRCS})
target_include_directories(lap_jpeg_host PRIVATE ${LAP_TUI} ${CC_PUBLIC_INCLUDE_DIRS})
target_link_libraries(lap_jpeg_host PUBLIC cartocore_host m)

# API 2.19: the JPEG calls: sizes, scaling, edges, broken files.
add_executable(test_lap_jpeg tests/test_lap_jpeg.c ${LAP_API_TEST_SOURCES})
target_include_directories(test_lap_jpeg PRIVATE ${LAP_TUI} ${FW}/components/lakeshark)
target_link_libraries(test_lap_jpeg lap3d_host m $<$<BOOL:${WIN32}>:ws2_32>)
add_test(NAME test_lap_jpeg COMMAND test_lap_jpeg)

get_property(lap2_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(t IN LISTS lap2_targets)
  get_target_property(lap2_type ${t} TYPE)
  if(NOT lap2_type STREQUAL "EXECUTABLE")
    continue()
  endif()
  get_target_property(lap2_sources ${t} SOURCES)
  set(lap2_add "")
  if("${lap2_sources}" MATCHES "ls_lap_api\.c|ls_lap_sys\.c")
    list(APPEND lap2_add ${LAP_TUI}/ls_desk_host.c ${LAP_TUI}/ls_lap_system.c ${LAP_TUI}/ls_lap_radio.c ${LAP_TUI}/ls_lap_radio_sim.c ${LAP_TUI}/ls_lap_audio.c
         ${LAP_TUI}/ls_lap_events.c ${LAP_TUI}/ls_lap_grants.c
         ${LAP_TUI}/ls_lap_net_audio.c ${LAP_TUI}/ls_lap_wifi_http.c ${LAP_TUI}/ls_lap_udp.c
         ${LAP_TUI}/ls_lap_mdns.c ${LAP_TUI}/ls_lap_netdiag.c ${LAP_TUI}/ls_lap_ble_client.c ${LAP_TUI}/ls_node_lines.c ${LAP_TUI}/ls_lap_sound.c)
    target_compile_definitions(${t} PRIVATE LS_TIME_HOST=1)
    if(t STREQUAL "test_lap_host" OR t STREQUAL "test_lap_service")
      list(APPEND lap2_add ${FW}/bench/shims/lap_rx_log.c)
    endif()
    # Radio RX API 2.4: use the same pure DSP/decoder implementations.
    foreach(rx24_source IN ITEMS
        apps/fm/fm_dsp.c apps/fm/fm_lr_dsp.c apps/fm/pocsag.c apps/fm/aprs.c apps/fm/ais.c apps/fm/same.c apps/fm/flex.c
        apps/acars/acars.c apps/acars/acars_msk.c apps/acars/acars_resample.c
        apps/adsb/mode-s.c dsp/hf_demod.c core/ls_time.c
        apps/p25/dsp_pipeline.c apps/p25/p25_cqpsk_controls.c apps/p25/p25_tsbk.c apps/p25/p25p1_check_nid.c)
      string(REPLACE "." "\\." rx24_pattern "${rx24_source}")
      if(NOT "${lap2_sources}" MATCHES "${rx24_pattern}")
        list(APPEND lap2_add ${FW}/components/lakeshark/${rx24_source})
      endif()
    endforeach()

    list(APPEND lap2_add ${LAP_TUI}/ls_lap_radio_io.c ${LAP_TUI}/ls_lap_channels.c
         ${FW}/bench/shims/ls_lap_radio_io_sim.c ${FW}/components/lakeshark/radio/tx_policy.c
         ${FW}/components/lakeshark/radio/burst_trig.c ${FW}/components/lakeshark/radio/bits_mod.c
         ${FW}/components/lakeshark/core/scan_sd_store.c ${FW}/components/lakeshark/nfc/ndef.c)
    target_compile_definitions(${t} PRIVATE LS_SCAN_SD_ROOT="sdcard/channels")
    if(NOT "${lap2_sources}" MATCHES "subghz_file\.c")
      if(t STREQUAL "test_lap_host" OR t STREQUAL "test_lap_service")
        list(APPEND lap2_add $<TARGET_OBJECTS:subghz_file_obj>)
      else()
        list(APPEND lap2_add ${APP}/subghz/subghz_file.c)
      endif()
    endif()
    # A user app's messages to ROUTINES go through its hook.
    if(NOT "${lap2_sources}" MATCHES "ls_rt_hook\\.c")
      list(APPEND lap2_add ${LAP_TUI}/ls_rt_hook.c)
    endif()
    # API 2.2: what the board's watchers see, behind lap_seen_*.
    if(NOT "${lap2_sources}" MATCHES "ls_seen\\.c")
      list(APPEND lap2_add ${LAP_TUI}/ls_seen.c)
    endif()
    # API 2.6: lap_map_node, other meshes' nodes for MAP.
    if(NOT "${lap2_sources}" MATCHES "ls_extnodes\\.c")
      list(APPEND lap2_add $<TARGET_OBJECTS:ls_extnodes_obj>)
    endif()
    if(NOT "${lap2_sources}" MATCHES "ls_lap_nodes\\.c")
      if(t STREQUAL "test_lap_host" OR t STREQUAL "test_lap_service")
        list(APPEND lap2_add $<TARGET_OBJECTS:ls_lap_nodes_obj>)
      else()                                              # lssim wants the half its map reads
        list(APPEND lap2_add ${LAP_TUI}/ls_lap_nodes.c)
      endif()
    endif()
    if(NOT "${lap2_sources}" MATCHES "core/ls_nodes\\.c")
      list(APPEND lap2_add $<TARGET_OBJECTS:ls_nodes_obj>)
    endif()
    if(NOT "${lap2_sources}" MATCHES "ls_inbox\\.c")
      list(APPEND lap2_add $<TARGET_OBJECTS:ls_inbox_obj>)
    endif()
    list(APPEND lap2_add ${LAP_TUI}/ls_lap_inbox.c $<TARGET_OBJECTS:ls_xlate_obj>)
    # API 2.16: lap_cell_*, over made-up cells in the board's own book.
    foreach(cell_source IN ITEMS cell_book cell_core)
      if(NOT "${lap2_sources}" MATCHES "cell/${cell_source}\\.c")
        list(APPEND lap2_add ${FW}/components/lakeshark/apps/cell/${cell_source}.c)
      endif()
    endforeach()
    list(APPEND lap2_add ${LAP_TUI}/ls_lap_cell.c ${FW}/bench/shims/ls_lap_cell_sim.c)
    # API 2.18: lap_hear_* and lap_heard, over made-up senders.
    list(APPEND lap2_add ${LAP_TUI}/ls_lap_heard.c ${FW}/bench/shims/ls_heard_sim.c)
    # API 2.19: menus in a desk window's bar, and JPEG through CartoCore's decoder.
    list(APPEND lap2_add ${LAP_TUI}/ls_lap_menu.c ${LAP_TUI}/ls_lap_jpeg.c)
    target_link_libraries(${t} lap_jpeg_host)
    if(NOT "${lap2_sources}" MATCHES "ls_deskui\\.c")
      target_compile_definitions(${t} PRIVATE LS_LAP_NO_DESK=1)
    endif()
    # API 2.21: lap_range_*, over a made-up other board.
    list(APPEND lap2_add ${LAP_TUI}/ls_lap_range.c ${FW}/bench/shims/ls_range_sim.c)
    # API 2.17: lap_map_*; the map itself only where the MAP screen is built in.
    if(t STREQUAL "test_lap_host" OR t STREQUAL "test_lap_service")
      list(APPEND lap2_add $<TARGET_OBJECTS:ls_lap_map_obj>)
    else()
      list(APPEND lap2_add ${LAP_TUI}/ls_lap_map.c)
    endif()
    # API 2.20: the voice and pager logs; empty where the receivers are not built in.
    list(APPEND lap2_add ${LAP_TUI}/ls_lap_talk.c)
    if(NOT t MATCHES "^lssim")
      list(APPEND lap2_add ${FW}/bench/shims/lap_map_none.c)
      if(NOT "${lap2_sources}" MATCHES "ls_talk\\.c")
        list(APPEND lap2_add ${FW}/bench/shims/ls_talk_none.c)
      endif()
    endif()
    target_include_directories(${t} PRIVATE ${FW}/components/libcarto/upstream/include)
    target_include_directories(${t} PRIVATE ${FW}/components/lakeshark)
    # The user pin map behind lap_pin_*: the map from sdcard/lakeshark/pins.txt.
    if(t STREQUAL "test_lap_host" OR t STREQUAL "test_lap_service")
      list(APPEND lap2_add $<TARGET_OBJECTS:ls_lap_pins_obj> ${LAP_TUI}/ls_geo.c ${FW}/bench/shims/lap_loader_none.c)
    else()
      list(APPEND lap2_add ${LAP_TUI}/ls_lap_pins.c)      # a test may name another board's pins
    endif()
    list(APPEND lap2_add ${FW}/components/lakeshark/board/ls_upin.c)
    target_include_directories(${t} PRIVATE ${FW}/components/lakeshark/board ${APP}/subghz)
    # API 2.15: lap_mixrf_*, on the simulated keyboard the MIXRF screen also has.
    if(NOT t STREQUAL "test_radio_release")
      list(APPEND lap2_add ${LAP_TUI}/ls_lap_mixrf.c)
      if(NOT "${lap2_sources}" MATCHES "ls_mixrf_sim\\.c")
        list(APPEND lap2_add ${FW}/bench/shims/ls_mixrf_sim.c)
      endif()
    endif()
    # API 2.7: raw capture; the host side replays a pcapng.
    list(APPEND lap2_add ${LAP_TUI}/ls_lap_capture.c)
    # API 2.1: services and the board's controls. lssim draws them with the
    # real widgets; the other targets get recording stand-ins.
    list(APPEND lap2_add ${LAP_TUI}/ls_lap_service.c ${LAP_TUI}/ls_lap_kit.c ${LAP_TUI}/ls_lap_dsp.c)
    target_include_directories(${t} PRIVATE ${FW}/components/lakeshark/core ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/nfc)
    if(NOT "${lap2_sources}" MATCHES "ls_options\\.c")
      list(APPEND lap2_add ${FW}/bench/shims/lap_kit_widgets.c)
      if(NOT "${lap2_sources}" MATCHES "ls_tui_touch\\.c|ls_touch_none\\.c")
        list(APPEND lap2_add ${FW}/bench/shims/ls_touch_none.c)   # a slider's drag, with no finger
      endif()
    elseif(NOT "${lap2_sources}" MATCHES "tui_controls\\.c")
      list(APPEND lap2_add ${LAP_TUI}/tuilib/tui_controls.c ${LAP_TUI}/tuilib/tui_widgets.c)   # tui_sparkline
    endif()
    if(NOT "${lap2_sources}" MATCHES "dsp/spectrum\.c")
      list(APPEND lap2_add ${FW}/components/lakeshark/dsp/spectrum.c)
    endif()
    if(NOT "${lap2_sources}" MATCHES "ls_lap_storage\.c")
      list(APPEND lap2_add ${LAP_TUI}/ls_lap_storage.c)
    endif()
  endif()
  if("${lap2_sources}" MATCHES "ls_lap_api\.c|ls_lap_sys\.c|fm/pocsag\.c|fm/flex\.c|fm/aprs_store\.c|fm/ais_store\.c")
    if(NOT "${lap2_sources}" MATCHES "core/ls_decoded\.c")
      list(APPEND lap2_add ${FW}/components/lakeshark/core/ls_decoded.c)
    endif()
  endif()
  # The LoRa port's header toggle reads the user pin map's spi.* roles.
  if("${lap2_sources}" MATCHES "ls_lora_port\\.c" AND NOT "${lap2_sources};${lap2_add}" MATCHES "ls_upin\\.c")
    list(APPEND lap2_add ${FW}/components/lakeshark/board/ls_upin.c)
  endif()
  if(lap2_add)
    target_sources(${t} PRIVATE ${lap2_add})
  endif()
endforeach()

# Digital modes (FT8 / FT4 / WSPR): codecs and slot decoders, host round trips.
set(DIGI_CORE
    ${APP}/digi/digi_fft.c ${APP}/digi/digi_ftx.c ${APP}/digi/digi_ftx_tables.c
    ${APP}/digi/digi_msg.c)
ls_add_test(test_digi_ftx ${DIGI_CORE})
target_include_directories(test_digi_ftx PRIVATE ${APP}/digi)
ls_add_test(test_digi_wspr ${APP}/digi/digi_fft.c ${APP}/digi/digi_wspr.c)
target_include_directories(test_digi_wspr PRIVATE ${APP}/digi)
ls_add_test(test_digi_engine ${DIGI_CORE} ${APP}/digi/digi_engine.c)
target_include_directories(test_digi_engine PRIVATE ${APP}/digi)

# Outside memory for the next app: who gives back, and the outlines' way out
# and home again.
ls_add_test(test_psram_room)
target_include_directories(test_psram_room PRIVATE ${FW}/components/apps/tui)
ls_add_test(test_globe_keep ${FW}/components/apps/tui/ls_map_ink.c ${FW}/components/apps/tui/ls_splash_world.c
    ${FW}/components/apps/tui/tuilib/tui_core.c shims/put_glass_plain.c)
target_include_directories(test_globe_keep PRIVATE ${LS_TUI_APP_INCLUDES} ${FW}/components/ls_textpack/include
    ${FW}/components/libcarto/upstream/include)

# TIME MACHINE: the stage, decimating ring and tape; clips REC can read and a
# page decoded from one; the timeline that reads ls_decoded.
set(TMACH ${FW}/components/lakeshark/core)
ls_add_test(test_tmach_ring ${TMACH}/ls_tmach_ring.c)
# pocsag.c publishes its pages onto core/ls_decoded.c (SDK 2.0).
ls_add_test(test_tmach_clip ${TMACH}/ls_tmach_clip.c ${TMACH}/ls_tmach_ring.c
    ${APP}/rec/rec_sidecar.c ${APP}/fm/fm_dsp.c ${APP}/fm/pocsag.c
    ${FW}/components/apps/tui/experiments/pager_iq.c ${TMACH}/ls_decoded.c)
target_include_directories(test_tmach_clip PRIVATE ${APP}/rec ${APP}/fm
    ${FW}/components/apps/tui/experiments ${CMAKE_CURRENT_SOURCE_DIR}/fixtures)
ls_add_test(test_tmach_timeline ${TMACH}/ls_tmach_timeline.c ${TMACH}/ls_decoded.c)
# ls_decoded readers: bounded scans per critical section, same answers.
ls_add_test(test_decoded_next ${TMACH}/ls_decoded.c)
# lssim draws TIME MACHINE from the real worker, fed by LSSIM_TMACH.
ls_sigid_pack(lssim)
target_sources(lssim PRIVATE ${SIGID_DSP} ${TMACH}/ls_tmach.c ${TMACH}/ls_tmach_ring.c ${TMACH}/ls_tmach_clip.c
    ${TMACH}/ls_tmach_timeline.c
    ${FW}/components/apps/tui/screens/ext/scr_tmach.c)
target_sources(lssim PRIVATE ${TMACH}/ls_observation.c)
get_target_property(lssim_sources lssim SOURCES)
if(NOT "${lssim_sources}" MATCHES "core/ls_decoded\.c")
    target_sources(lssim PRIVATE ${TMACH}/ls_decoded.c)
endif()
if(NOT "${lssim_sources}" MATCHES "rec/rec_sidecar\\.c")
    target_sources(lssim PRIVATE ${APP}/rec/rec_sidecar.c)
endif()
# The worker end to end: taps, WHAT WAS THAT?, the clip, the timeline link,
# and replay through the real pager chains.
ls_add_test(test_tmach_service ${SIGID_DSP} ${FW}/components/lakeshark/dsp/spectrum.c ${TMACH}/ls_tmach.c ${TMACH}/ls_tmach_ring.c ${TMACH}/ls_tmach_clip.c
    ${TMACH}/ls_tmach_timeline.c ${TMACH}/ls_decoded.c ${APP}/rec/rec_sidecar.c
    ${FW}/components/apps/tui/ls_tmach_decode.c ${APP}/fm/fm_dsp.c ${APP}/fm/pocsag.c
    ${APP}/fm/fm_mode_label.c ${FW}/components/apps/tui/experiments/pager_iq.c)
ls_sigid_pack(test_tmach_service)
target_include_directories(test_tmach_service PRIVATE ${FW}/components/lakeshark/dsp ${LS_TUI_APP_INCLUDES} ${FW}/components/lakeshark
    ${APP}/rec ${APP}/fm ${APP}/p25 ${FW}/components/apps/tui/experiments ${CMAKE_CURRENT_SOURCE_DIR}/fixtures)
target_compile_definitions(test_tmach_service PRIVATE TMACH_DEFAULTS="${FW}/data/tmach/config.json")

# FM broadcast extras on the FM screen: stereo/RDS station card, airband and
# CB scanner, SSTV pictures, weather channels.
set(FM_BCAST_UI_SRCS
    ${FW}/components/apps/tui/screens/main/fm_stations.c
    ${FW}/components/apps/tui/screens/main/fm_rds_view.c
    ${FW}/components/apps/tui/screens/main/fm_air_view.c
    ${FW}/components/apps/tui/screens/main/fm_sstv_view.c
    ${APP}/fm/air_scan.c
    ${APP}/fm/fm_bcast.c
    ${FW}/components/lakeshark/dsp/rds.c)
target_sources(test_tui_screens PRIVATE ${FM_BCAST_UI_SRCS} shims/fm_sstv_palette_stub.c)
target_sources(lssim PRIVATE ${FM_BCAST_UI_SRCS} tools/lssim_bcast.c
    ${FW}/components/apps/tui/screens/main/fm_sstv_palette.c ${APP}/sstv/sstv.c)
ls_add_test(test_air_scan ${APP}/fm/air_scan.c)
ls_add_test(test_sstv ${APP}/sstv/sstv.c)
target_include_directories(test_sstv PRIVATE ${APP}/sstv)
ls_add_test(test_learn ${FW}/components/apps/tui/learn/ln_core.c ${FW}/components/apps/tui/ls_node_lines.c)
target_include_directories(test_learn PRIVATE ${FW}/components/apps/tui ${FW}/components/apps/tui/learn)
if(WIN32)
  set(LEARN ${FW}/components/apps/tui/learn/ln_core.c ${FW}/components/apps/tui/learn/ln_net.c ${FW}/components/apps/tui/party/party_proto.c)
  ls_add_test(test_learn_net ${LEARN})
  # Its own clock and main (it starts itself again), so without the harness library.
  add_executable(test_learn_run tests/test_learn_run.c ${LEARN} ${FW}/components/apps/tui/learn/ln_run.c ${FW}/components/apps/tui/ls_node_lines.c)
  target_include_directories(test_learn_run PRIVATE $<TARGET_PROPERTY:ls_harness,INTERFACE_INCLUDE_DIRECTORIES>)
  target_compile_definitions(test_learn_run PRIVATE $<TARGET_PROPERTY:ls_harness,INTERFACE_COMPILE_DEFINITIONS>)
  add_test(NAME test_learn_run COMMAND test_learn_run)
  target_compile_definitions(test_learn_run PRIVATE LN_DIR="learn_card")
  foreach(t test_learn_net test_learn_run)
    target_include_directories(${t} PRIVATE ${FW}/components/apps/tui ${FW}/components/apps/tui/learn ${FW}/components/apps/tui/party
      ${FW}/components/lakeshark ${FW}/components/lakeshark/board ${FW}/components/lakeshark/core)
    target_link_libraries(${t} ws2_32)
  endforeach()
endif()
ls_add_test(test_rtltcp ${FW}/components/apps/tui/rtltcp/rtltcp_core.c)
ls_add_test(test_files_look ${FW}/components/apps/tui/screens/ext/files_look.c)
target_include_directories(test_files_look PRIVATE ${FW}/components/apps/tui/screens/ext)
ls_add_test(test_rtltcp_watch ${FW}/components/apps/tui/rtltcp/rtltcp_watch.c)
target_include_directories(test_rtltcp_watch PRIVATE ${FW}/components/apps/tui/rtltcp)
target_include_directories(test_rtltcp PRIVATE ${FW}/components/apps/tui/rtltcp)
target_compile_definitions(test_rtltcp PRIVATE RTLTCP_ADVERT="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sigid_meshcore_advert_910525_sf7_bw62k5.iq16")
ls_add_test(test_fm_bcast ${APP}/fm/fm_bcast.c ${FW}/components/lakeshark/dsp/rds.c)
target_sources(test_fm_bcast PRIVATE ${APP}/fm/fm_dsp.c)
target_include_directories(test_fm_bcast PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${FW}/components/lakeshark/core ${FW}/components/lakeshark/rx)
set_source_files_properties(tests/test_fm_bcast.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")
# app_fm.c on the host: the broadcast extras it calls on the LR path.
target_sources(test_fm_lr_runtime PRIVATE shims/fm_bcast_glue_stub.c
    ${APP}/fm/fm_wfm.c ${APP}/fm/fm_bcast.c
    ${FW}/components/lakeshark/dsp/wfm_mpx.c ${FW}/components/lakeshark/dsp/rds.c
    ${APP}/fm/fm_hf.c ${FW}/components/lakeshark/dsp/hf_demod.c ${APP}/sstv/sstv.c)
target_include_directories(test_fm_lr_runtime PRIVATE ${FW}/components/lakeshark/dsp ${APP}/sstv)

# Text packs (components/ls_textpack) as the T-Display builds them: the generator
# over the firmware sources (and test_ls_textpack.c's own ids), CartoCore's zstd
# decoder, and the Ukrainian table packed. Every packed string must equal the
# literal the compiler reads; the language suite runs again on the packed table.
if(TARGET cartocore_host)
    find_package(Python3 QUIET COMPONENTS Interpreter)
endif()
if(TARGET cartocore_host AND Python3_Interpreter_FOUND)
    set(LS_TEXT_GEN ${FW}/components/ls_textpack/gen/textpack_gen.py)
    set(LS_TEXT_GEN_OUT ${CMAKE_CURRENT_BINARY_DIR}/ls_textpack_gen)
    set(LS_TEXT_SCAN ${FW}/main ${FW}/components/apps ${FW}/components/lakeshark
                     ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ls_textpack.c
                     ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ls_textpack_printf.c)
    file(GLOB_RECURSE LS_TEXT_SCANNED CONFIGURE_DEPENDS
         ${FW}/main/*.c ${FW}/main/*.cpp ${FW}/main/*.h
         ${FW}/components/apps/*.c ${FW}/components/apps/*.cpp ${FW}/components/apps/*.h
         ${FW}/components/lakeshark/*.c ${FW}/components/lakeshark/*.cpp ${FW}/components/lakeshark/*.h)
    add_custom_command(
        OUTPUT ${LS_TEXT_GEN_OUT}/ls_textpack_ids.h ${LS_TEXT_GEN_OUT}/ls_textpack_data.c ${LS_TEXT_GEN_OUT}/ls_textpack_src.c
        COMMAND ${Python3_EXECUTABLE} ${LS_TEXT_GEN} text --root=${FW} --src-table ${LS_TEXT_GEN_OUT} ${LS_TEXT_SCAN}
        DEPENDS ${LS_TEXT_GEN} ${FW}/components/ls_textpack/gen/lszstd.py ${LS_TEXT_SCANNED}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ls_textpack.c
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ls_textpack_printf.c
        VERBATIM)
    add_custom_command(
        OUTPUT ${LS_TEXT_GEN_OUT}/ls_i18n_pack.c ${LS_TEXT_GEN_OUT}/ls_i18n_pack.h
        COMMAND ${Python3_EXECUTABLE} ${LS_TEXT_GEN} i18n ${FW}/components/apps/tui/ls_i18n_uk.h
                ${LS_TEXT_GEN_OUT}/ls_i18n_pack.c ${LS_TEXT_GEN_OUT}/ls_i18n_pack.h
        DEPENDS ${LS_TEXT_GEN} ${FW}/components/ls_textpack/gen/lszstd.py ${FW}/components/apps/tui/ls_i18n_uk.h
        VERBATIM)
    add_library(ls_text_packed STATIC ${FW}/components/ls_textpack/ls_textpack.c
        ${LS_TEXT_GEN_OUT}/ls_textpack_data.c ${LS_TEXT_GEN_OUT}/ls_i18n_pack.c)
    target_include_directories(ls_text_packed PUBLIC ${FW}/components/ls_textpack/include ${LS_TEXT_GEN_OUT})
    target_compile_definitions(ls_text_packed PUBLIC LS_TEXT_PACKED=1)
    target_link_libraries(ls_text_packed PUBLIC cartocore_host)

    ls_add_test(test_ls_textpack ${LS_TEXT_GEN_OUT}/ls_textpack_src.c)
    target_link_libraries(test_ls_textpack ls_text_packed)
    # LS_PRINTF / LS_FPRINTF / LS_SNPRINTF through the packed wrappers
    ls_add_test(test_ls_textpack_printf)
    target_link_libraries(test_ls_textpack_printf ls_text_packed)

    # ls_i18n.c as the T-Display compiles it: a wrapper, so the many plain
    # builds of ls_i18n.c in this directory stay plain
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/ls_i18n_packed_copy.c
         "#define LS_I18N_PACKED 1\n#include \"${FW}/components/apps/tui/ls_i18n.c\"\n")
    ls_add_test(test_ls_i18n_pack
        ${CMAKE_CURRENT_BINARY_DIR}/ls_i18n_packed_copy.c
        ${FW}/components/apps/tui/tuilib/tui_core.c)
    target_include_directories(test_ls_i18n_pack PRIVATE
        ${FW}/components/apps/tui ${FW}/components/apps/tui/tuilib ${FW}/bench/shims)
    target_link_libraries(test_ls_i18n_pack ls_text_packed)


    # the existing language suite, unchanged, over the packed table
    add_executable(test_ui_language_packed tests/test_ui_language.c
        ${CMAKE_CURRENT_BINARY_DIR}/ls_i18n_packed_copy.c
        ${FW}/components/apps/tui/tuilib/tui_core.c
        ${FW}/components/apps/tui/ls_font_cyr.c
        ${FW}/components/apps/tui/ls_font_mono_14.c
        ${FW}/components/apps/tui/ls_font_mono_16.c
        ${FW}/components/apps/tui/ls_font_mono_24.c
        ${FW}/components/lakeshark/core/settings_schema.c)
    target_link_libraries(test_ui_language_packed ls_harness m ls_text_packed)
    target_include_directories(test_ui_language_packed PRIVATE
        ${FW}/components/apps/tui
        ${FW}/components/apps/tui/tuilib
        ${FW}/components/lakeshark/core
        ${FW}/bench/shims)
    add_test(NAME test_ui_language_packed COMMAND test_ui_language_packed)

    # glyph bitmaps from the generated font files, against the originals
    set(LS_FONT_SRCS ls_font_mono_14.c ls_font_mono_16.c ls_font_mono_24.c ls_font_cyr.c)
    set(LS_FONT_IN)
    set(LS_FONT_GEN)
    foreach(f ${LS_FONT_SRCS})
        list(APPEND LS_FONT_IN ${FW}/components/apps/tui/${f})
        list(APPEND LS_FONT_GEN ${LS_TEXT_GEN_OUT}/fonts/${f})
    endforeach()
    add_custom_command(OUTPUT ${LS_FONT_GEN}
        COMMAND ${Python3_EXECUTABLE} ${LS_TEXT_GEN} fonts ${LS_TEXT_GEN_OUT}/fonts ${LS_FONT_IN}
        DEPENDS ${LS_TEXT_GEN} ${FW}/components/ls_textpack/gen/lszstd.py ${LS_FONT_IN}
        VERBATIM)
    ls_add_test(test_ls_fontpack ${LS_FONT_GEN})
    target_include_directories(test_ls_fontpack PRIVATE ${FW}/components/lakeshark ${FW}/components/apps/tui ${FW}/bench/shims)
    target_link_libraries(test_ls_fontpack ls_text_packed)

    # the translator with its words packed, as the CoreP4X builds it
    add_custom_command(OUTPUT ${LS_TEXT_GEN_OUT}/xlate/mt_xlate_es_en_z.h
        COMMAND ${Python3_EXECUTABLE} ${LS_TEXT_GEN} words ${FW}/components/apps/tui/xlate/mt_xlate_es_en.h XL_POOL ${LS_TEXT_GEN_OUT}/xlate/mt_xlate_es_en_z.h
        DEPENDS ${LS_TEXT_GEN} ${FW}/components/ls_textpack/gen/lszstd.py ${FW}/components/apps/tui/xlate/mt_xlate_es_en.h
        VERBATIM)
    add_executable(test_mt_xlate_packed tests/test_mt_xlate.c ${LS_XLATE_SRCS} ${LS_TEXT_GEN_OUT}/xlate/mt_xlate_es_en_z.h)
    target_compile_definitions(test_mt_xlate_packed PRIVATE LS_XLATE_PACKED=1)
    target_include_directories(test_mt_xlate_packed PRIVATE ${FW}/components/apps/tui/xlate ${LS_TEXT_GEN_OUT}/xlate ${FW}/bench/shims)
    target_link_libraries(test_mt_xlate_packed ls_harness m ls_text_packed)
    add_test(NAME test_mt_xlate_packed COMMAND test_mt_xlate_packed)

    # the encoder itself, against libzstd when this Python has it (3.14+)
    add_test(NAME test_lszstd COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_lszstd.py")
endif()

# Desktop input queue/codec on the host, shared with firmware.
add_executable(test_input tests/test_input.c ${FW}/components/apps/tui/ls_input.c)
target_include_directories(test_input PRIVATE ${LS_TUI_APP_INCLUDES})
target_link_libraries(test_input PRIVATE Threads::Threads)
add_test(NAME test_input COMMAND test_input)
target_sources(lssim PRIVATE ${FW}/components/apps/tui/ls_input.c tools/lssim_input.c)
target_compile_definitions(lssim PRIVATE LSSIM_HAS_INPUT_FINGER=1)

if(Python3_Interpreter_FOUND)
    add_test(NAME test_lsweb_input COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_lsweb_input.py)
endif()
find_program(LS_INPUT_NODE NAMES node)
if(LS_INPUT_NODE)
    add_test(NAME test_screen_input COMMAND ${LS_INPUT_NODE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_screen_input.js)
else()
    ls_left_out(test_screen_input "no node")
endif()

# The desk window-manager test links what the router test links.
target_sources(test_desk_wm PRIVATE shims/ls_route_hw_fake.c)
target_compile_definitions(test_desk_wm PRIVATE LS_FIELD_SAMPLE_STUB=1 LS_TUI_THEME_STUB=1)
target_sources(test_desk_wm PRIVATE ${FW}/components/apps/tui/ls_wordmark.c)
target_link_libraries(test_desk_wm music_analysis_host)
# ls_lap_sys.c closes what an app had of the cell radio.
target_compile_definitions(test_desk_wm PRIVATE LS_LAP_NO_DESK=1)      # no ls_lap_api.c here
target_sources(test_desk_wm PRIVATE ${FW}/components/apps/tui/ls_lap_cell.c shims/ls_lap_cell_sim.c ${FW}/components/apps/tui/ls_lap_heard.c shims/ls_heard_sim.c
    ${FW}/components/apps/tui/ls_lap_menu.c
    ${FW}/components/apps/tui/ls_lap_range.c shims/ls_range_sim.c
    ${APP}/cell/cell_book.c ${APP}/cell/cell_core.c)
target_include_directories(test_desk_wm PRIVATE ${APP}/cell ${FW}/components/lakeshark)

# Keep every host renderer's font indices identical to firmware.
get_property(LS_HOST_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(t IN LISTS LS_HOST_TARGETS)
    get_target_property(srcs ${t} SOURCES)
    if("${srcs}" MATCHES "ls_font_list\\.c")
        target_sources(${t} PRIVATE ${FW}/components/apps/tui/ls_font_mono_11.c
                                   ${FW}/components/apps/tui/ls_font_mono_13.c)
    endif()
endforeach()

target_sources(test_tui_font PRIVATE ${FW}/components/apps/tui/ls_font_mono_11.c
                                    ${FW}/components/apps/tui/ls_font_mono_13.c)
if(LS_INPUT_NODE)
    add_test(NAME test_screen_resolution COMMAND ${LS_INPUT_NODE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_screen_resolution.js)
    add_test(NAME test_screen_pcfont COMMAND ${LS_INPUT_NODE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_screen_pcfont.js)
else()
    ls_left_out(test_screen_resolution "no node")
    ls_left_out(test_screen_pcfont "no node")
endif()

target_sources(test_tui_font PRIVATE ${FW}/components/apps/tui/ls_font_cyr.c
                                    ${FW}/components/apps/tui/tuilib/tui_core.c)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_panel_resolution COMMAND ${Python3_EXECUTABLE} -B
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_panel_resolution.py ${CMAKE_C_COMPILER})
endif()

# MAP pointer math over the real viewport and input channels.
ls_add_test(test_map_navigation
    ${FW}/components/apps/tui/ls_map.c ${FW}/components/apps/tui/ls_maptiles.c ${FW}/components/apps/tui/ls_tui_touch.c
    ${PMT}/upstream/zeromesh_pmtiles.c
    ${CARTO}/src/carto.c ${CARTO}/src/framebuffer.c ${CARTO}/src/geom.c
    ${CARTO}/src/mvt.c ${CARTO}/src/raster.c ${CARTO}/src/style.c)
target_include_directories(test_map_navigation PRIVATE ${LS_TUI_APP_INCLUDES}
    ${FW}/components/lakeshark ${CARTO}/include ${CARTO}/src ${PMT}/upstream ${PMT}/compat)
target_compile_options(test_map_navigation PRIVATE -ffunction-sections -fdata-sections)
target_link_options(test_map_navigation PRIVATE -Wl,--gc-sections)
set_source_files_properties(tests/test_map_navigation.c PROPERTIES COMPILE_OPTIONS "-fwhole-program")
# Exercise the simulator's production touch bridge and the real lap_touch API.
target_sources(test_desk_wm PRIVATE tools/lssim_input.c
    ${FW}/components/apps/tui/ls_input.c ${FW}/components/apps/tui/ls_lap_sys.c)
target_compile_definitions(test_desk_wm PRIVATE LSSIM_HAS_INPUT_FINGER=1)

# Pure SDK helpers compile into each app; never add firmware exports.
file(GLOB LAP_SDK_LIB CONFIGURE_DEPENDS ${FW}/app-sdk/lib/*.c)
# Games/assets: library allocations are caller-owned; no simulator-only backend.
target_sources(lssim PRIVATE ${LAP_SDK_LIB})
# The one library that allocates, from the app's own memory as on the board.
set_source_files_properties(${FW}/app-sdk/lib/lap_httpd.c PROPERTIES COMPILE_OPTIONS "-include;${FW}/app-sdk/tools/sim_alloc.h")
target_include_directories(lssim PRIVATE ${FW}/app-sdk/lib)
include(${CMAKE_CURRENT_SOURCE_DIR}/shims/lap_contracts.cmake)

# API 2.5 games/assets: same pure libraries used by board apps and Studio.
add_executable(test_lap_games_assets ${FW}/app-sdk/tests/test_games_assets.c
    ${FW}/app-sdk/lib/lap_assets.c ${FW}/app-sdk/lib/lap_game.c ${FW}/app-sdk/lib/lap_music.c)
target_include_directories(test_lap_games_assets PRIVATE ${FW}/app-sdk/lib ${FW}/app-sdk/include)
target_compile_options(test_lap_games_assets PRIVATE -Wall -Wextra -Werror -UNDEBUG)   # assert is the test
target_link_libraries(test_lap_games_assets $<$<NOT:$<BOOL:${WIN32}>>:m>)
add_test(NAME test_lap_games_assets COMMAND test_lap_games_assets)

# Radio RX API 2.4: P25 DSP diagnostic sink for the headless simulator.
target_sources(lssim PRIVATE shims/lap_rx_log.c)

# API 2.4 networking, Bluetooth and audio contracts (no GUI/external services).
add_executable(test_lap_net_audio tests/test_lap_net_audio.c
  ${LAP_TUI}/ls_lap_net_audio.c ${LAP_TUI}/ls_lap_wifi_http.c
  ${LAP_TUI}/ls_lap_udp.c ${LAP_TUI}/ls_lap_mdns.c ${LAP_TUI}/ls_lap_netdiag.c
  ${LAP_TUI}/ls_lap_ble_client.c ${LAP_TUI}/ls_node_lines.c ${LAP_TUI}/ls_lap_sound.c)
target_include_directories(test_lap_net_audio PRIVATE ${LAP_TUI})
target_link_libraries(test_lap_net_audio $<$<BOOL:${WIN32}>:ws2_32>)
add_test(NAME test_lap_net_audio COMMAND test_lap_net_audio)

# API 2.9 GATT client: simulator contracts, and main/ble_lap_client.c over a NimBLE fake.
add_executable(test_lap_ble_gatt29 tests/test_lap_ble_gatt29.c
  ${LAP_TUI}/ls_lap_net_audio.c ${LAP_TUI}/ls_lap_wifi_http.c
  ${LAP_TUI}/ls_lap_udp.c ${LAP_TUI}/ls_lap_mdns.c ${LAP_TUI}/ls_lap_netdiag.c
  ${LAP_TUI}/ls_lap_ble_client.c ${LAP_TUI}/ls_node_lines.c ${LAP_TUI}/ls_lap_sound.c)
target_include_directories(test_lap_ble_gatt29 PRIVATE ${LAP_TUI})
target_link_libraries(test_lap_ble_gatt29 $<$<BOOL:${WIN32}>:ws2_32>)
add_test(NAME test_lap_ble_gatt29 COMMAND test_lap_ble_gatt29)
add_executable(test_lap_ble_client_host tests/test_lap_ble_client_host.c
  ${LAP_TUI}/ls_lap_ble_client.c ${LAP_TUI}/ls_node_lines.c ${FW}/main/ble_lap_client.c)
target_include_directories(test_lap_ble_client_host PRIVATE ${LAP_TUI} ${FW}/bench/shims)
target_compile_definitions(test_lap_ble_client_host PRIVATE LS_LAP_CLIENT_HOST_TEST=1 LS_LAP_BLE_NO_SIM=1)
add_test(NAME test_lap_ble_client_host COMMAND test_lap_ble_client_host)

# API 2.8 network diagnostics over the simulator's fixed LAN.
add_executable(test_lap_netdiag tests/test_lap_netdiag.c
  ${LAP_TUI}/ls_lap_net_audio.c ${LAP_TUI}/ls_lap_wifi_http.c
  ${LAP_TUI}/ls_lap_udp.c ${LAP_TUI}/ls_lap_mdns.c ${LAP_TUI}/ls_lap_netdiag.c
  ${LAP_TUI}/ls_lap_ble_client.c ${LAP_TUI}/ls_node_lines.c ${LAP_TUI}/ls_lap_sound.c)
target_include_directories(test_lap_netdiag PRIVATE ${LAP_TUI})
target_link_libraries(test_lap_netdiag $<$<BOOL:${WIN32}>:ws2_32>)
add_test(NAME test_lap_netdiag COMMAND test_lap_netdiag)
add_test(NAME test_lap_netdiag_apps COMMAND ${Python3_EXECUTABLE} ${FW}/app-sdk/tests/test_netdiag28.py)
set_tests_properties(test_lap_netdiag_apps PROPERTIES ENVIRONMENT "LS_BENCH_BUILD=${CMAKE_CURRENT_BINARY_DIR}")
if(TEST test_net_apps_qol_ui)
    # Both phone fixtures start THROUGHPUT on the same loopback address.
    set_tests_properties(test_lap_netdiag_apps test_net_apps_qol_ui PROPERTIES RESOURCE_LOCK throughput_phone)
endif()

# API 2.4 radio I/O: production protection also under the actual chip tests.
get_property(radio_io_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(t IN LISTS radio_io_targets)
  get_target_property(srcs ${t} SOURCES)
  if("${srcs}" MATCHES "board/ls_lora\\.c" AND NOT "${srcs}" MATCHES "radio/tx_policy\\.c")
    target_sources(${t} PRIVATE ${FW}/components/lakeshark/radio/tx_policy.c)
    target_include_directories(${t} PRIVATE ${FW}/components/lakeshark/radio)
  endif()
endforeach()

# API 2.5 scripted app journeys, including missing hardware and SD fixtures.
add_test(NAME test_lap_sensor_examples COMMAND ${Python3_EXECUTABLE}
    ${FW}/bench/tests/test_lap_sensor_examples.py $<TARGET_FILE:lssim>)

# API 2.6 HackRF TX / desktop host: physical driver and native-viewer fakes.
add_test(NAME test_hackrf_tx COMMAND ${Python3_EXECUTABLE} ${FW}/bench/tests/test_hackrf_tx.py)
add_test(NAME test_desk_host COMMAND ${Python3_EXECUTABLE} ${FW}/bench/tests/test_desk_host.py)
find_program(LS_DESK_NODE node)
if(LS_DESK_NODE)
    add_test(NAME test_desk_viewer COMMAND ${LS_DESK_NODE} ${FW}/bench/tests/test_desk_viewer.js
        ${FW}/components/apps/tui/web/screen.js)
else()
    ls_left_out(test_desk_viewer "no node")
endif()

# API 2.6: Bluetooth peripheral roles, common copied queues plus host fixtures.
get_property(periph_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(t IN LISTS periph_targets)
  get_target_property(srcs ${t} SOURCES)
  if("${srcs}" MATCHES "ls_lap_net_audio\\.c")
    target_sources(${t} PRIVATE ${LAP_TUI}/ls_lap_ble_peripheral.c)
  endif()
endforeach()
# API 2.6: Bluetooth peripheral contracts and build-disabled board variant.
foreach(t IN ITEMS test_lap_ble_peripheral test_lap_ble_peripheral_disabled)
  add_executable(${t} tests/test_lap_ble_peripheral.c ${LAP_TUI}/ls_lap_ble_peripheral.c)
  target_include_directories(${t} PRIVATE ${LAP_TUI})
  add_test(NAME ${t} COMMAND ${t})
endforeach()
target_compile_definitions(test_lap_ble_peripheral_disabled PRIVATE LS_LAP_PERIPH_DISABLED=1)
add_executable(test_lap_ble_peripheral_host tests/test_lap_ble_peripheral_host.c
    ${LAP_TUI}/ls_lap_ble_peripheral.c ${FW}/main/ble_lap_peripheral.c)
target_include_directories(test_lap_ble_peripheral_host PRIVATE ${LAP_TUI})
target_compile_definitions(test_lap_ble_peripheral_host PRIVATE LS_LAP_PERIPH_HOST_TEST=1
    CONFIG_LS_LAP_BLE_ADVERTISER=1 CONFIG_LS_LAP_GATT_SERVER=1 CONFIG_LS_LAP_HID_DEVICE=1)
add_executable(test_lap_ble_advertiser_only tests/test_lap_ble_peripheral_host.c
    ${LAP_TUI}/ls_lap_ble_peripheral.c ${FW}/main/ble_lap_peripheral.c)
target_include_directories(test_lap_ble_advertiser_only PRIVATE ${LAP_TUI})
target_compile_definitions(test_lap_ble_advertiser_only PRIVATE LS_LAP_PERIPH_HOST_TEST=1
    CONFIG_LS_LAP_BLE_ADVERTISER=1 CONFIG_LS_LAP_GATT_SERVER=0 CONFIG_LS_LAP_HID_DEVICE=0)
add_test(NAME test_lap_ble_advertiser_only COMMAND test_lap_ble_advertiser_only)
add_test(NAME test_lap_ble_peripheral_host COMMAND test_lap_ble_peripheral_host)

# The synthetic peer is a bench backend; firmware only keeps the copied service.
get_property(periph_sim_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(t IN LISTS periph_sim_targets)
  get_target_property(srcs ${t} SOURCES)
  if("${srcs}" MATCHES "ls_lap_ble_peripheral\\.c")
    target_sources(${t} PRIVATE ${FW}/bench/shims/ls_lap_ble_peripheral_sim.c)
  endif()
endforeach()

# Same complete runtime/loader as the on tests, with the optional board services
# compiled out. Validate ABI resolution, capability masks and immediate errors.
get_target_property(lap_board_sources test_lap_services26 SOURCES)
list(FILTER lap_board_sources EXCLUDE REGEX "test_lap_services26\\.c$")
add_executable(test_lap_board_features tests/test_lap_board_features.c ${lap_board_sources})
target_include_directories(test_lap_board_features PRIVATE ${LAP_TUI} ${FW}/components/lakeshark ${FW}/components/libcarto/upstream/include
    ${FW}/components/lakeshark/core ${FW}/components/lakeshark/radio ${FW}/components/lakeshark/nfc)
get_target_property(lap_board_libs test_lap_services26 LINK_LIBRARIES)     # what its sources call for
target_link_libraries(test_lap_board_features ${lap_board_libs})
target_compile_definitions(test_lap_board_features PRIVATE LS_LAP_SD_ROOT="lap-board-sd" LS_LAP_NO_DESK=1
    LS_LAP_PERIPH_DISABLED=1 CONFIG_LS_LAP_WORKER_DSP=0 CONFIG_LS_LAP_HACKRF_TX=0
    CONFIG_LS_LAP_NFC=0 CONFIG_LS_LAP_MDNS=0 LS_TIME_HOST=1)
add_test(NAME test_lap_board_features COMMAND test_lap_board_features)

# Runtime add-on pins (board/ls_pins.c): every board file that asks ls_pin()
# for a GPIO needs the table, which reads NVS only on the device.
get_property(_pins_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(t IN LISTS _pins_targets)
  get_target_property(_srcs ${t} SOURCES)
  if("${_srcs}" MATCHES "board/ls_(spi|i2c|gps|lora|lora_port)\\.c" AND
     NOT "${_srcs}" MATCHES "ls_pins\\.c")
    target_sources(${t} PRIVATE ${FW}/components/lakeshark/board/ls_pins.c)
  endif()
endforeach()

# The two packs suites share the lf_packs_root scratch folder: never run them at once.
set_tests_properties(test_fault_packs PROPERTIES RESOURCE_LOCK lf_packs_root)
if(TEST test_fault_packs_old)
    set_tests_properties(test_fault_packs_old PROPERTIES RESOURCE_LOCK lf_packs_root)
endif()

foreach(detector IN ITEMS lr_link_detect lr_reader_detect)
    add_executable(test_${detector} tests/test_${detector}.c
        ${FW}/components/lakeshark/radio/${detector}.c)
    add_test(NAME test_${detector} COMMAND test_${detector})
endforeach()

add_executable(test_lr2021_survey tests/test_lr2021_survey.c
    ${FW}/components/lakeshark/radio/lr_link_detect.c
    ${FW}/components/lakeshark/radio/lr_reader_detect.c)
add_test(NAME test_lr2021_survey COMMAND test_lr2021_survey)
# Desk kit (ls_deskui.c, ls_deskframe.c): the shared button, tab and waterfall code and
# the radio apps call it when drawn in a desk window, so every target that compiles one
# of them needs the kit, plus stand-ins for the input and screen calls it makes when the
# target has no touch layer or router of its own.
# Tests that #include ls_tui_ui.c, a waterfall or a screen .c directly (not in SOURCES).
# The shared key bar measures the font before choosing a three-row strip.
# These cell-only tests supply their surface directly, without a panel.
foreach(t test_character_mix_helpers test_tui_picker test_radio_select test_options
          test_scan_shell test_tui_keyboard test_tui_quick test_map_place_search)
    target_sources(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shims/tui_font.c)
endforeach()

set(_desk_include_tests test_character_mix_helpers test_falls_display test_files_safety
    test_freqs_desk test_map_place_search test_radio_select test_radios_status
    test_tui_button_centre test_tui_calls test_tui_keyboard test_tui_p25_calls test_tui_picker
    test_tui_quick test_tui_waterfall_claim test_tui_waterfall_scale test_tui_waterfall_stall
    test_wf_span_mark)
get_property(_desk_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(t IN LISTS _desk_targets)
  get_target_property(_type ${t} TYPE)
  if(NOT _type STREQUAL "EXECUTABLE")
    continue()
  endif()
  get_target_property(_srcs ${t} SOURCES)
  if("${_srcs}" MATCHES "(ls_tui_ui|ls_waterfall|scr_[a-z_]+|ls_audio_view|ls_deskframe)\\.c"
     OR t IN_LIST _desk_include_tests)
    if(NOT "${_srcs}" MATCHES "ls_deskui\\.c")
      target_sources(${t} PRIVATE ${FW}/components/apps/tui/ls_deskui.c)
    endif()
    if(NOT "${_srcs}" MATCHES "ls_deskframe\\.c")
      target_sources(${t} PRIVATE ${FW}/components/apps/tui/ls_deskframe.c)
    endif()
    if(t IN_LIST _desk_include_tests)
      file(READ ${CMAKE_CURRENT_SOURCE_DIR}/tests/${t}.c _tsrc)
      if(NOT _tsrc MATCHES "ls_tui_input_mods\\(void\\)[ \t\r\n]*{" AND
         NOT "${_srcs}" MATCHES "(ls_tui_touch|ls_touch_none)\\.c")
        target_sources(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shims/tui_desk_mods_stub.c)
      endif()
      if(NOT _tsrc MATCHES "ls_tui_screen_current\\(void\\)[ \t\r\n]*{")
        target_sources(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shims/tui_desk_screen_stub.c)
      endif()
    endif()
  endif()
endforeach()
# Two narrow tests reach the desk kit through a screen file; they stub their own parts of
# ls_tui_ui.c, so they get only the two calls the kit makes (shims/desk_kit_ui_stub.c).
target_sources(test_freqs_desk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shims/desk_kit_ui_stub.c
    ${CMAKE_CURRENT_SOURCE_DIR}/shims/ls_compact_none.c)
target_sources(test_radios_status PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shims/desk_kit_ui_stub.c)
target_compile_definitions(test_radios_status PRIVATE DESK_KIT_STUB_UNKEEP=1)

# HOME's layout tree (ls_home_layout.c): text form, default tree, editor operations.
add_executable(test_home_layout tests/test_home_layout.c ${FW}/components/apps/tui/ls_home_layout.c)
target_include_directories(test_home_layout PRIVATE ${FW}/components/apps/tui ${FW}/components/apps/tui/tuilib)
add_test(NAME test_home_layout COMMAND test_home_layout)

# Pure URH analysis core with synthetic I/Q and protocol fixtures.
add_executable(test_lap_sig tests/test_lap_sig.c
  ${FW}/app-sdk/lib/lap_sig_est.c ${FW}/app-sdk/lib/lap_sig_demod.c
  ${FW}/app-sdk/lib/lap_sig_code.c ${FW}/app-sdk/lib/lap_sig_fields.c
  ${FW}/app-sdk/lib/lap_sig_crc.c ${FW}/app-sdk/lib/lap_sig_mod.c)
target_include_directories(test_lap_sig PRIVATE ${FW}/app-sdk/lib)
target_compile_definitions(test_lap_sig PRIVATE LAP_SIG_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
set_target_properties(test_lap_sig PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(test_lap_sig PRIVATE -Wall -Wextra -Werror -Wdouble-promotion)
target_link_libraries(test_lap_sig PRIVATE $<$<NOT:$<BOOL:${WIN32}>>:m>)
add_test(NAME test_lap_sig COMMAND test_lap_sig)

# DISSECT projects: the project file, names, the sliding finger, and card work cut at every step.
add_executable(test_ds_proj tests/test_ds_proj.c
  ${FW}/app-sdk/apps/dissect/ds_proj.c ${FW}/app-sdk/apps/dissect/ds_store.c)
target_include_directories(test_ds_proj PRIVATE ${FW}/app-sdk/apps/dissect ${FW}/app-sdk/lib ${FW}/app-sdk/include)
target_compile_options(test_ds_proj PRIVATE -Wall -Wextra)
add_test(NAME test_ds_proj COMMAND test_ds_proj)

ls_add_test(test_atemos)
ls_add_test(test_ls_uls)
target_include_directories(test_ls_uls PRIVATE ${FW}/components/lakeshark/core)
target_compile_definitions(test_ls_uls PRIVATE ULS_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/uls_fixture.lsul")

add_executable(test_ls_chandb tests/test_ls_chandb.c ${FW}/components/lakeshark/core/ls_chandb.c)
target_include_directories(test_ls_chandb PRIVATE ${FW}/components/lakeshark/core)
target_compile_definitions(test_ls_chandb PRIVATE
    CHANDB_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    CHANDB_TEST_PATH="${CMAKE_CURRENT_BINARY_DIR}/test_ls_chandb.bin")
target_link_libraries(test_ls_chandb PRIVATE Threads::Threads $<$<NOT:$<BOOL:${WIN32}>>:m>)
add_test(NAME test_ls_chandb COMMAND test_ls_chandb)

ls_add_test(test_ls_chandb_board ${FW}/main/ls_chandb_board.c ${FW}/main/ls_chandb_console.c
    ${FW}/components/lakeshark/core/ls_chandb.c ${FW}/components/lakeshark/core/ls_decoded.c
    ${FW}/components/lakeshark/core/scan_channels.c)
target_include_directories(test_ls_chandb_board BEFORE PRIVATE ${FW}/bench/shims/scan_store
    ${FW}/bench/shims ${FW}/main)
target_compile_definitions(test_ls_chandb_board PRIVATE
    LS_CHANDB_CARD_ROOT="${CMAKE_CURRENT_BINARY_DIR}"
    LS_CHANDB_PATH="${CMAKE_CURRENT_BINARY_DIR}/test_ls_chandb_board.bin")

# The bearing map's live half where the compass and field worker are built
# in, a board without a compass elsewhere; plain glass without ls_tui.c.
foreach(t test_tui_screens lssim)
    if(TARGET ${t})
        target_sources(${t} PRIVATE ${FW}/components/apps/tui/ls_bearing_live.c)
    endif()
endforeach()
foreach(t test_tui_router test_tui_p25_screen test_desk_wm test_tui_render_cost test_tui_render_dump)
    if(TARGET ${t})
        target_sources(${t} PRIVATE shims/brg_live_none.c)
    endif()
endforeach()
foreach(t test_tui_screens test_tui_router test_tui_p25_screen test_desk_wm)
    if(TARGET ${t})
        target_sources(${t} PRIVATE shims/put_glass_plain.c)
    endif()
endforeach()

# Standalone BLE and LAP contract tests have no desktop input queue.
# lssim links the real input queue and exercises delivery to the desktop.
get_property(ble_host_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(ble_host_target IN LISTS ble_host_targets)
  if(ble_host_target MATCHES "^test_")
    get_target_property(ble_host_sources "${ble_host_target}" SOURCES)
    if(ble_host_sources MATCHES "ls_lap_ble_client\\.c" AND NOT ble_host_sources MATCHES "ls_input\\.c")
      target_sources("${ble_host_target}" PRIVATE shims/lap_input_sink.c)
    endif()
  endif()
endforeach()

add_executable(test_observation tests/test_observation.c ${TMACH}/ls_observation.c)
target_include_directories(test_observation PRIVATE ${TMACH})
target_compile_options(test_observation PRIVATE -UNDEBUG)
add_test(NAME test_obs_join COMMAND test_observation join)
add_test(NAME test_obs_backpressure COMMAND test_observation pressure)
add_test(NAME test_map_sources COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_map_sources.py" "$<TARGET_FILE:lssim>")
add_executable(test_mt_environment tests/test_mt_environment.c ${FW}/app-sdk/apps/meshtastic/mt_proto.c
    ${FW}/app-sdk/lib/lap_crypt.c ${FW}/app-sdk/apps/meshtastic/mt_pki.c
    ${FW}/app-sdk/apps/meshtastic/mt_region.c)
target_include_directories(test_mt_environment PRIVATE ${FW}/app-sdk/apps/meshtastic ${FW}/app-sdk/lib)
target_compile_options(test_mt_environment PRIVATE -UNDEBUG)
add_test(NAME test_mt_environment COMMAND test_mt_environment)

set(GEO_DIR ${FW}/components/apps/tui/geo)
set(GEO_GRID ${GEO_DIR}/ls_geo_grid.c ${GEO_DIR}/ls_geo_store.c)
target_compile_definitions(lssim PRIVATE LS_OFFLINE_LAYERS=1)
target_sources(lssim PRIVATE ${GEO_GRID} ${GEO_DIR}/ls_geo_live.c ${GEO_DIR}/ls_heat.c
    ${FW}/components/apps/tui/ls_map_overlay.c)
add_executable(test_geo_grid tests/test_geo_grid.c ${GEO_GRID})
target_include_directories(test_geo_grid PRIVATE ${GEO_DIR})
target_compile_options(test_geo_grid PRIVATE -UNDEBUG)
foreach(geo_case merge recover quota)
    add_test(NAME test_geo_${geo_case} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_geo_sd.py" "$<TARGET_FILE:test_geo_grid>" "${geo_case}")
endforeach()
add_test(NAME test_heat_render COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_heat_render.py" "$<TARGET_FILE:lssim>")
add_executable(test_geo_live tests/test_geo_live.c ${GEO_DIR}/ls_geo_grid.c ${GEO_DIR}/ls_geo_live.c)
target_include_directories(test_geo_live PRIVATE ${GEO_DIR} ${FW}/components/apps/tui ${CMAKE_CURRENT_SOURCE_DIR}/shims)
target_compile_options(test_geo_live PRIVATE -UNDEBUG)
target_link_libraries(test_geo_live PRIVATE m)
target_link_libraries(test_geo_grid PRIVATE m)
add_test(NAME test_geo_live COMMAND test_geo_live)

set(WX_DIR ${FW}/components/apps/tui/wx)
set(WX_NODE ${FW}/app-sdk/apps/tbeam_node)
# It reads weather lines the way the NODE app does, which an older NODE app cannot yet.
file(STRINGS ${WX_NODE}/node.h LS_WX_NODE REGEX "NL_WX1")
if(LS_WX_NODE)
    add_executable(test_wx tests/test_wx.c ${WX_DIR}/ls_wx.c ${APP}/adsb/uat_weather.c ${WX_NODE}/node_core.c)
    target_include_directories(test_wx PRIVATE ${WX_DIR} ${FW}/components/lakeshark ${WX_NODE} ${CMAKE_CURRENT_SOURCE_DIR}/shims)
    target_compile_options(test_wx PRIVATE -UNDEBUG)
    target_link_libraries(test_wx PRIVATE m)
    foreach(wx_case evt units bounds age)
        add_test(NAME test_wx_${wx_case} COMMAND test_wx "${wx_case}")
    endforeach()
endif()
target_sources(lssim PRIVATE ${WX_DIR}/ls_wx.c ${WX_DIR}/ls_wx_layer.c ${WX_DIR}/ls_wx_worker.c)

set(KIT_DIR ${FW}/components/apps/tui/mapkit)
target_sources(lssim PRIVATE ${KIT_DIR}/mk_photo.c ${KIT_DIR}/mk_fence.c ${KIT_DIR}/mk_log.c ${KIT_DIR}/mk_feed.c ${KIT_DIR}/mk_card.c ${KIT_DIR}/mk_app.c ${KIT_DIR}/mk_ui.c)
add_executable(test_mk_log tests/test_mk_log.c ${KIT_DIR}/mk_log.c)
target_include_directories(test_mk_log PRIVATE ${KIT_DIR})
target_compile_options(test_mk_log PRIVATE -UNDEBUG)
target_link_libraries(test_mk_log PRIVATE m)
add_test(NAME test_mk_log COMMAND test_mk_log)

# Private bench tests, present only in the private tree.
include(${CMAKE_CURRENT_SOURCE_DIR}/private_tests.cmake OPTIONAL)

# Last, so that every target is there. Tests and tools check with assert,
# wherever they live: a release build must not take it out.
get_property(LS_HOST_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(t IN LISTS LS_HOST_TARGETS)
    get_target_property(srcs ${t} SOURCES)
    list(FILTER srcs INCLUDE REGEX "(^|/)(tests|tools)/.*\\.(c|cpp)$")
    list(APPEND LS_ASSERT_FILES ${srcs})
endforeach()
list(REMOVE_DUPLICATES LS_ASSERT_FILES)
set_property(SOURCE ${LS_ASSERT_FILES} APPEND PROPERTY COMPILE_OPTIONS -UNDEBUG)

# Script tests that stood here unregistered until 12-24, so no full run had them and two had gone stale.
# What stays out, and why, stands in tests/unlisted.txt; test_every_test_is_listed holds that to it.
# A list may name a file that is not in this tree: it is passed over.
if(Python3_Interpreter_FOUND)
    foreach(t  c6_update desk_eth hosted_sdio_oom idf_sdmmc_recover idf_spi_dma lr_ble_queue lr_chip_frames
        lr_energy_persistence lr_fft_health lr_handheld_clock lr_pair_report lr_peak_alignment
        lr_peak_journal lr_peak_pair_bounds lr_printer_dwell lr_printer_dwell_compare lr_reader_timing
        lr_rotation lr_rssi_pair_bounds lr_split_schedule lr_timed_peak lr_utc_bridge lr_wall_clock lswifi
        module_ui nano_panel p25_lr_demod_guard p25_lr_dmr_tap p25_lr_front_pick p25_scan_read
        p25_scan_timing package_tdp4_rc player_create player_seek player_shutdown pmtiles_extract_args
        release_surface scan_import tdp4_slots update_park usb_attach_lifecycle)
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_${t}.py")
            continue()
        endif()
        add_test(NAME test_${t} COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_${t}.py")
    endforeach()
    foreach(t  api217 api219 api222 api223 apidoc beat ble_capture_reports cells216 chart fft lanes lap_crypt
        carrier_line carrier_newcomer carrier_walk morse_sim notices_sim nvoice said words
        lsdk_install pass phase1 plot polar plain store_publish trail week wifi_lr_dwell)
        if(NOT EXISTS "${FW}/app-sdk/tests/test_${t}.py")
            continue()
        endif()
        add_test(NAME test_sdk_${t} COMMAND "${Python3_EXECUTABLE}" -B "${FW}/app-sdk/tests/test_${t}.py")
        set_tests_properties(test_sdk_${t} PROPERTIES ENVIRONMENT "LS_BENCH_BUILD=${CMAKE_CURRENT_BINARY_DIR}")
    endforeach()
    # The libraries apps link, each with its C test, and the calls of API 2.18 to 2.21.
    foreach(t  ab alive api220 board_helpers bthome c_calls carrier_sky cloud condload cross cw day drops
        due echo fair held hidkeys lap_edit lap_rules lap_same lay low_api mix_new ndef pager paint press quiet roll
        stackuse stars system25 tap_talk tape visits voices lan_scan last letters lte_recording meet rate settle)
        if(NOT EXISTS "${FW}/app-sdk/tests/test_${t}.py")
            continue()
        endif()
        add_test(NAME test_sdk_${t} COMMAND "${Python3_EXECUTABLE}" -B "${FW}/app-sdk/tests/test_${t}.py")
        set_tests_properties(test_sdk_${t} PROPERTIES ENVIRONMENT "LS_BENCH_BUILD=${CMAKE_CURRENT_BINARY_DIR}")
    endforeach()
    add_test(NAME test_dsi_modules COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_dsi_modules.cmake")
    add_test(NAME test_fm_lr_limit COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fm_lr_limit.py" "$<TARGET_FILE:lssim>")
    add_test(NAME test_p4_start COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_p4_start.py" "${CC_IDF}")
    set_tests_properties(test_p4_start PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME test_level_turn COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_level_turn.py" "$<TARGET_FILE:lssim>")
    set_tests_properties(test_level_turn PROPERTIES ENVIRONMENT "LSSIM_TEST_OUT=${CMAKE_CURRENT_BINARY_DIR}/level-turn")
    add_test(NAME test_rterm_memory COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rterm_memory.py" "${CMAKE_C_COMPILER}")
    add_test(NAME test_sdk_mcp COMMAND "${Python3_EXECUTABLE}" -B "${FW}/app-sdk/mcp/tests/test_stdio.py")
    add_test(NAME test_node_app COMMAND "${Python3_EXECUTABLE}" -B "${FW}/app-sdk/apps/tbeam_node/test/run_tests.py")
    add_test(NAME test_pagers_app COMMAND "${Python3_EXECUTABLE}" -B "${FW}/app-sdk/apps/pagers/tests/test_pagers.py")
    if(EXISTS "${FW}/node/tbeam1w2/pad/test_nodepad.py")
        add_test(NAME test_node_pad COMMAND "${Python3_EXECUTABLE}" -B "${FW}/node/tbeam1w2/pad/test_nodepad.py")
    endif()
    # Apps in the simulator, on made-up signals only.
    foreach(t  ble_peripheral net_audio radio_io_sim tx_desktop26)
        if(NOT EXISTS "${FW}/app-sdk/tests/test_${t}.py")
            continue()
        endif()
        add_test(NAME test_sdk_${t} COMMAND "${Python3_EXECUTABLE}" -B "${FW}/app-sdk/tests/test_${t}.py")
        set_tests_properties(test_sdk_${t} PROPERTIES ENVIRONMENT "LS_BENCH_BUILD=${CMAKE_CURRENT_BINARY_DIR}")
    endforeach()
    add_test(NAME test_sdk_library_page COMMAND "${Python3_EXECUTABLE}" -B "${FW}/app-sdk/tests/test_libraries.py")
    set_tests_properties(test_sdk_library_page PROPERTIES ENVIRONMENT "LS_BENCH_BUILD=${CMAKE_CURRENT_BINARY_DIR}")
    foreach(t  add_linked order_once square)
        if(NOT EXISTS "${FW}/app-sdk/apps/tbeam_node/test/test_${t}.py")
            continue()
        endif()
        add_test(NAME test_node_app_${t} COMMAND "${Python3_EXECUTABLE}" -B "${FW}/app-sdk/apps/tbeam_node/test/test_${t}.py"
            "$<TARGET_FILE:lssim>" "${CMAKE_CURRENT_BINARY_DIR}/node-app/${t}")
    endforeach()
    if(EXISTS "${FW}/app-sdk/apps/tbeam_node/test/test_station_sim.py")
        add_test(NAME test_node_app_station COMMAND "${Python3_EXECUTABLE}" -B "${FW}/app-sdk/apps/tbeam_node/test/test_station_sim.py")
        set_tests_properties(test_node_app_station PROPERTIES ENVIRONMENT "LSSIM=$<TARGET_FILE:lssim>")
    endif()
    # The node's own firmware parts, each built small with the host gcc in a temporary folder.
    foreach(t  air band24 bughunt census cfg_migrate dwatch fun keymap mesh_line mesh_say mesh_tx mode pins pocsag radio_control rid
        sensors subghz tv uf2 usb_demux watch)
        if(NOT EXISTS "${FW}/node/tbeam1w2/test/run_${t}_test.py")
            continue()
        endif()
        add_test(NAME test_node_${t} COMMAND "${Python3_EXECUTABLE}" -B "${FW}/node/tbeam1w2/test/run_${t}_test.py")
    endforeach()
    if(EXISTS "${FW}/node/common/test/run_fleet_test.py")
        add_test(NAME test_node_fleet COMMAND "${Python3_EXECUTABLE}" -B "${FW}/node/common/test/run_fleet_test.py")
    endif()
    foreach(t  beacon motion)
        if(NOT EXISTS "${FW}/node/tbeam-supreme/test_${t}.py")
            continue()
        endif()
        add_test(NAME test_node_supreme_${t} COMMAND "${Python3_EXECUTABLE}" -B "${FW}/node/tbeam-supreme/test_${t}.py")
    endforeach()
    add_test(NAME test_installer_updater COMMAND "${Python3_EXECUTABLE}" -B "${FW}/host/installer/test_updater.py")
    foreach(t  cell_archive eth_perf ls_record release_elfs)
        if(NOT EXISTS "${FW}/tools/test_${t}.py")
            continue()
        endif()
        add_test(NAME test_tool_${t} COMMAND "${Python3_EXECUTABLE}" -B "${FW}/tools/test_${t}.py")
    endforeach()
    foreach(t  host_toolchain toolchain)
        if(NOT EXISTS "${FW}/host/installer/test_${t}.py")
            continue()
        endif()
        add_test(NAME test_installer_${t} COMMAND "${Python3_EXECUTABLE}" -B "${FW}/host/installer/test_${t}.py")
    endforeach()
    add_test(NAME test_art_check COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/art_check.py")
    add_test(NAME test_c6_view COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_c6_view.py")
    set_tests_properties(test_c6_view PROPERTIES ENVIRONMENT "LS_BENCH_BUILD=${CMAKE_CURRENT_BINARY_DIR}")
endif()

add_test(NAME test_build_identity COMMAND "${CMAKE_COMMAND}" -Wno-dev -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_build_identity.cmake")
if(EXISTS "${FW}/node/tbeam1w2/test/test_bme280.c")
    add_executable(test_bme280 ${FW}/node/tbeam1w2/test/test_bme280.c)
    target_include_directories(test_bme280 PRIVATE ${FW}/node/tbeam1w2/main)
    target_compile_options(test_bme280 PRIVATE -UNDEBUG)
    target_link_libraries(test_bme280 m)
    add_test(NAME test_bme280 COMMAND test_bme280)
endif()
# An older MESHLING test has no stand-in for the calls lap_day makes.
file(STRINGS ${FW}/app-sdk/apps/meshling/tests/test_meshling.c LS_MESHLING_STAND_IN REGEX "lap_caps")
if(LS_MESHLING_STAND_IN)
    add_executable(test_meshling ${FW}/app-sdk/apps/meshling/tests/test_meshling.c ${FW}/app-sdk/lib/lap_stars.c
        ${FW}/app-sdk/lib/lap_sky.c ${FW}/app-sdk/lib/lap_day.c)
    target_include_directories(test_meshling PRIVATE ${FW}/app-sdk/include ${FW}/app-sdk/lib)
    target_compile_options(test_meshling PRIVATE -UNDEBUG -ffunction-sections -fdata-sections)
    target_link_options(test_meshling PRIVATE -Wl,--gc-sections)
    target_link_libraries(test_meshling m)
    add_test(NAME test_meshling COMMAND test_meshling)
endif()
ls_add_test(test_acars_app ${APP}/acars/acars_app.c ${APP}/acars/acars.c ${APP}/acars/acars_msk.c)
target_include_directories(test_acars_app PRIVATE ${APP}/acars)
ls_add_test(test_acars_resample ${FW}/bench/fixtures/acars_gen.c ${APP}/acars/acars_resample.c ${APP}/acars/acars.c ${APP}/acars/acars_msk.c)
target_include_directories(test_acars_resample PRIVATE ${FW}/bench/fixtures ${APP}/acars)
foreach(t sim_tilt sim_touch)
    if(LS_INPUT_NODE)
        add_test(NAME test_installer_${t} COMMAND ${LS_INPUT_NODE} ${FW}/host/installer/test_${t}.js)
    else()
        ls_left_out(test_installer_${t} "no node")
    endif()
endforeach()
if(LS_INPUT_NODE)
    add_test(NAME test_sdk_csource COMMAND ${LS_INPUT_NODE} ${FW}/app-sdk/tests/test_csource.js)
else()
    ls_left_out(test_sdk_csource "no node")
endif()
add_test(NAME test_every_test_is_listed COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_every_test_is_listed.py" "${CMAKE_CURRENT_BINARY_DIR}")

# Every test above ends with 77 when what it needs is not here; the runner counts those apart.
add_test(NAME test_run_ctest COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_run_ctest.py")
ls_count_skips()

# ADS-B's screen plays an air log: in the simulator with the real reader and
# decoder behind it, in a test of the screens with nothing.
get_property(_air_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_target IN LISTS _air_targets)
    get_target_property(_sources ${_target} SOURCES)
    if("${_sources}" MATCHES "scr_adsb\\.c")
        set(_air adsb_filter.c ls_air_id.c)
        if(_target STREQUAL "lssim")
            target_sources(lssim PRIVATE ${FW}/bench/shims/air_replay_sim.c)
            list(APPEND _air air_log.c air_tape.c mode-s.c adsb_decode.c uat_decode.c)
        else()
            target_sources(${_target} PRIVATE ${FW}/bench/shims/air_replay_fake.c)
        endif()
        foreach(_f IN LISTS _air)
            if(NOT "${_sources}" MATCHES "adsb/${_f}")
                target_sources(${_target} PRIVATE ${APP}/adsb/${_f})
            endif()
        endforeach()
    elseif("${_sources}" MATCHES "ls_lap_api\\.c" AND NOT "${_sources}" MATCHES "adsb/ls_air_id")
        target_sources(${_target} PRIVATE ${APP}/adsb/ls_air_id.c)      # an app asks for the tail number
    endif()
endforeach()
