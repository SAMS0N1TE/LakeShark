set(APPS_DIR ./)
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB_RECURSE APPS_C_SRCS ${APPS_DIR}/*.c)
else()
    file(GLOB_RECURSE APPS_C_SRCS CONFIGURE_DEPENDS ${APPS_DIR}/*.c)
endif()
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB_RECURSE APPS_CPP_SRCS ${APPS_DIR}/*.cpp)
else()
    file(GLOB_RECURSE APPS_CPP_SRCS CONFIGURE_DEPENDS ${APPS_DIR}/*.cpp)
endif()

if(NOT CONFIG_LS_BOARD_T_DISPLAY_P4 AND NOT CONFIG_LS_PANEL_RUNTIME)   # TILES and CartoCore: the T-Display and a Nano with the TUI
    list(FILTER APPS_C_SRCS EXCLUDE REGEX "/(ls_cartocore|ls_cells_world)\\.c$")
    list(FILTER APPS_C_SRCS EXCLUDE REGEX "/scr_tiles.c$")
endif()

# The desktop shell (tui/desk) is for a board whose screen is the PC's: the
# Nano's runtime panel. Every other build leaves it out.
if(NOT CONFIG_LS_PANEL_RUNTIME)
    list(FILTER APPS_C_SRCS EXCLUDE REGEX "/tui/desk/")
endif()

# LAKE TV's screen goes with its receiver (LS_HAS_LAKE_TV): the T-Display
# and the CoreP4X.
if(NOT CONFIG_LS_BOARD_T_DISPLAY_P4 AND NOT CONFIG_LS_BOARD_M5_COREP4X)
    list(FILTER APPS_C_SRCS EXCLUDE REGEX "/(scr_tv|ls_aim)\\.c$")
endif()

if(CONFIG_LS_LR2021_ONLY)
    list(FILTER APPS_C_SRCS EXCLUDE REGEX "/(scr_cell|scr_cell_list|cell_who|cell_here|ls_catch_ui)\.c$")
else()
    list(FILTER APPS_C_SRCS EXCLUDE REGEX "/ls_catch_stub\.c$")
endif()

# Apps kept in the internal app storage as firmware modules (tui/ls_mod.h)
# are not compiled into the image; build_modules.py builds them below.
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ls_modules.cmake)
ls_modules_filter(APPS_C_SRCS "components/apps/")
# The native P4 TX worker and the optional RX module both use the framer.
if(CONFIG_LS_TDP4_UNIVERSAL)
    list(APPEND APPS_C_SRCS "${CMAKE_CURRENT_LIST_DIR}/modules/star_dmr/star_dmr.c")
    list(REMOVE_DUPLICATES APPS_C_SRCS)
else()
    list(FILTER APPS_C_SRCS EXCLUDE REGEX "/star_dmr/star_dmr_(encoder|voice|ambe)[.]c$")
endif()

# Glyph bitmaps packed where the zstd decoder is linked: these four are
# compiled from a generated copy (below) instead of as they are.
set(LS_FONT_PACKED ls_font_mono_11.c ls_font_mono_13.c ls_font_mono_14.c ls_font_mono_16.c ls_font_mono_24.c ls_font_cyr.c)
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND (CONFIG_LS_BOARD_T_DISPLAY_P4 OR CONFIG_LS_PANEL_RUNTIME))
    list(FILTER APPS_C_SRCS EXCLUDE REGEX "/ls_font_(mono_11|mono_13|mono_14|mono_16|mono_24|cyr)\\.c$")
endif()

# LINK's phone code, and the desk's.
list(APPEND APPS_C_SRCS ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/qrcodegen.c)
# The text being edited: NOTES here, lap_edit in apps.
list(APPEND APPS_C_SRCS ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/ls_textbuf.c)

# The pure half of app-sdk/lib/lap_ids (file format, UUIDs, name lines): the
# firmware's Bluetooth names (tui/ls_ble_names.c) read the files the apps do.
list(APPEND APPS_C_SRCS ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_ids_fmt.c)
# The Drone Watch lays its 2.4 GHz sweeps over each other with it, on every board; the DRONES module reads them.
list(APPEND APPS_C_SRCS ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_wide_sweep.c)

# MAP and DRONES share the Remote ID reader.
list(APPEND APPS_C_SRCS ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_rid.c)

# What DRONES, SWEEP, WARDRIVE, SUB-GHZ, CELL WATCH and METERS take from app-sdk/lib: in the image where those screens are, which is
# every board without modules and the CoreP4X (LS_APP_MODULES_SMALL). Elsewhere it goes into their modules.
set(LS_SCREEN_LIB ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_sky.c
    ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_wide.c
    ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_room.c
    ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_spot.c
    ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_press.c
    ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_bits.c
    ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_cross.c
    ${CMAKE_CURRENT_LIST_DIR}/../../app-sdk/lib/lap_meter.c)
ls_modules_filter(LS_SCREEN_LIB "app-sdk/lib/")
list(APPEND APPS_C_SRCS ${LS_SCREEN_LIB})

idf_component_register(
    SRCS ${APPS_C_SRCS} ${APPS_CPP_SRCS}
    INCLUDE_DIRS ${APPS_DIR}
    LDFRAGMENTS linker.lf
    REQUIRES espressif__mdns ls_textpack espressif__elf_loader mbedtls console esp_timer libcarto pmtiles meshcore esp_event esp_wifi esp_netif lwip esp_hw_support esp_app_format nvs_flash esp_mm bsp_extra esp32_p4_wifi6_touch_lcd_4b espressif__esp_lcd_touch_gt911 esp_http_client esp_http_server json vfs lakeshark esp_adc esp_driver_jpeg chmorgan__esp-file-iterator chmorgan__esp-audio-player david-cermak__libssh)

# The StarLight receivers are part of the image where the storage is too small for their module.
if(CONFIG_LS_STARLIGHT_RX AND CONFIG_LS_APP_MODULES_SMALL)
    set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/modules/star_p25.c PROPERTIES
        COMPILE_FLAGS "-O2 -DSTAR_P25_BUILTIN")
endif()

target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../../data/drone-watch/defaults.json" TEXT)
if(CONFIG_LS_BOARD_M5_COREP4X)      # no Wi-Fi to fetch outlines with: the image brings its own (ls_globe.c)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../../data/coast/coast.lsp" BINARY)
endif()

# Firmware modules: built from the same tree with the firmware's own flags,
# before this component compiles, because the image carries their hashes,
# their proxy screens and the table of symbols they import. The script only
# rewrites what changed. The storage image (main/CMakeLists.txt) is made
# from build/storage_root, which it also stages.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND CONFIG_LS_APP_MODULES)
    idf_build_get_property(LS_MOD_PY PYTHON)
    idf_build_get_property(LS_MOD_PROJECT PROJECT_DIR)
    set(LS_MOD_OUT ${CMAKE_BINARY_DIR}/ls_modules)
    add_custom_target(ls_modules_gen ALL
        COMMAND ${LS_MOD_PY} ${CMAKE_CURRENT_LIST_DIR}/modules/build_modules.py
                --project ${LS_MOD_PROJECT} --build ${CMAKE_BINARY_DIR}
        BYPRODUCTS ${LS_MOD_OUT}/ls_mod_exports.S ${LS_MOD_OUT}/ls_mod_table.inc ${LS_MOD_OUT}/ls_mod_config.h
                   ${LS_MOD_OUT}/ls_mod_weak.ld ${LS_MOD_OUT}/ls_lap_exports_fw.inc
        COMMENT "Building firmware modules"
        VERBATIM)
    add_dependencies(${COMPONENT_LIB} ls_modules_gen)
    set_source_files_properties(${LS_MOD_OUT}/ls_mod_exports.S PROPERTIES GENERATED TRUE)
    target_sources(${COMPONENT_LIB} PRIVATE ${LS_MOD_OUT}/ls_mod_exports.S)
    target_include_directories(${COMPONENT_LIB} PUBLIC ${LS_MOD_OUT})
    target_link_options(${COMPONENT_LIB} INTERFACE "-T${LS_MOD_OUT}/ls_mod_weak.ld")
endif()

# The Ukrainian table (tui/ls_i18n_uk.h, edited as it is) built into zstd
# frames where the decoder is linked; ls_i18n.c decodes it when Ukrainian is
# first chosen. See components/ls_textpack.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND (CONFIG_LS_BOARD_T_DISPLAY_P4 OR CONFIG_LS_PANEL_RUNTIME))
    idf_build_get_property(LS_I18N_PY PYTHON)
    idf_component_get_property(LS_TEXT_DIR ls_textpack COMPONENT_DIR)
    set(LS_I18N_GEN ${LS_TEXT_DIR}/gen/textpack_gen.py)
    set(LS_I18N_OUT ${CMAKE_CURRENT_BINARY_DIR}/i18n)
    set(LS_I18N_CMD ${LS_I18N_PY} ${LS_I18N_GEN} i18n ${CMAKE_CURRENT_LIST_DIR}/tui/ls_i18n_uk.h
                    ${LS_I18N_OUT}/ls_i18n_pack.c ${LS_I18N_OUT}/ls_i18n_pack.h)
    execute_process(COMMAND ${LS_I18N_CMD} RESULT_VARIABLE LS_I18N_RC)
    if(NOT LS_I18N_RC EQUAL 0)
        message(FATAL_ERROR "textpack_gen.py i18n failed (${LS_I18N_RC})")
    endif()
    add_custom_command(OUTPUT ${LS_I18N_OUT}/ls_i18n_pack.c ${LS_I18N_OUT}/ls_i18n_pack.h
        COMMAND ${LS_I18N_CMD}
        DEPENDS ${LS_I18N_GEN} ${LS_TEXT_DIR}/gen/lszstd.py ${CMAKE_CURRENT_LIST_DIR}/tui/ls_i18n_uk.h
        COMMENT "Packing the Ukrainian table"
        VERBATIM)
    target_sources(${COMPONENT_LIB} PRIVATE ${LS_I18N_OUT}/ls_i18n_pack.c)
    target_include_directories(${COMPONENT_LIB} PRIVATE ${LS_I18N_OUT})
    set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/tui/ls_i18n.c PROPERTIES
        COMPILE_DEFINITIONS LS_I18N_PACKED=1)

    # The fonts: each file as written, its bitmap tables replaced by one PSRAM
    # array that a constructor fills from a zstd frame before app_main. The
    # glyph tables, sizes and every pointer the renderer reads stay as they are.
    set(LS_FONT_OUT ${CMAKE_CURRENT_BINARY_DIR}/fonts)
    set(LS_FONT_IN)
    set(LS_FONT_GEN_OUT)
    foreach(f ${LS_FONT_PACKED})
        list(APPEND LS_FONT_IN ${CMAKE_CURRENT_LIST_DIR}/tui/${f})
        list(APPEND LS_FONT_GEN_OUT ${LS_FONT_OUT}/${f})
    endforeach()
    set(LS_FONT_CMD ${LS_I18N_PY} ${LS_I18N_GEN} fonts ${LS_FONT_OUT} ${LS_FONT_IN})
    execute_process(COMMAND ${LS_FONT_CMD} RESULT_VARIABLE LS_FONT_RC)
    if(NOT LS_FONT_RC EQUAL 0)
        message(FATAL_ERROR "textpack_gen.py fonts failed (${LS_FONT_RC})")
    endif()
    add_custom_command(OUTPUT ${LS_FONT_GEN_OUT}
        COMMAND ${LS_FONT_CMD}
        DEPENDS ${LS_I18N_GEN} ${LS_TEXT_DIR}/gen/lszstd.py ${LS_FONT_IN}
        COMMENT "Packing the glyph bitmaps"
        VERBATIM)
    target_sources(${COMPONENT_LIB} PRIVATE ${LS_FONT_GEN_OUT})
    set_source_files_properties(${LS_FONT_GEN_OUT} PROPERTIES
        INCLUDE_DIRECTORIES ${CMAKE_CURRENT_LIST_DIR}/tui)

    if(CONFIG_LS_TDP4_UNIVERSAL AND CONFIG_COMPILER_OPTIMIZATION_SIZE)
        set(LS_ICON_HEADER ${CMAKE_CURRENT_LIST_DIR}/tui/ls_icons.h)
        set(LS_ICON_ART ${CMAKE_CURRENT_LIST_DIR}/tui/ls_icons_px.inc)
        set(LS_ICON_PACK ${LS_FONT_OUT}/ls_icons_px_packed.inc)
        add_custom_command(OUTPUT ${LS_ICON_PACK}
            COMMAND ${LS_I18N_PY} ${LS_I18N_GEN} icons ${LS_ICON_HEADER} ${LS_ICON_ART} ${LS_ICON_PACK}
            DEPENDS ${LS_I18N_GEN} ${LS_TEXT_DIR}/gen/lszstd.py ${LS_ICON_HEADER} ${LS_ICON_ART}
            COMMENT "Packing the built-in pixel icons"
            VERBATIM)
        set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/tui/ls_icons.c PROPERTIES
            COMPILE_DEFINITIONS LS_ICON_PX_PACKED=1 INCLUDE_DIRECTORIES ${LS_FONT_OUT}
            OBJECT_DEPENDS ${LS_ICON_PACK})
    endif()
endif()

# The translator's 144 KB of words, packed the same way, where the image holds every app.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND CONFIG_LS_BOARD_M5_COREP4X)
    set(LS_XL_DIR ${CMAKE_CURRENT_LIST_DIR}/tui/xlate)
    set(LS_XL_OUT ${CMAKE_CURRENT_BINARY_DIR}/xlate/mt_xlate_es_en_z.h)
    add_custom_command(OUTPUT ${LS_XL_OUT}
        COMMAND ${LS_I18N_PY} ${LS_I18N_GEN} words ${LS_XL_DIR}/mt_xlate_es_en.h XL_POOL ${LS_XL_OUT}
        DEPENDS ${LS_I18N_GEN} ${LS_TEXT_DIR}/gen/lszstd.py ${LS_XL_DIR}/mt_xlate_es_en.h
        COMMENT "Packing the translator's words"
        VERBATIM)
    set_source_files_properties(${LS_XL_DIR}/mt_xlate.c PROPERTIES
        COMPILE_DEFINITIONS LS_XLATE_PACKED=1 INCLUDE_DIRECTORIES ${CMAKE_CURRENT_BINARY_DIR}/xlate
        OBJECT_DEPENDS ${LS_XL_OUT})
endif()

# The web screen's page (ls_rterm.c), its scripts inline and gzipped here so
# that the readable files are the ones kept; the icons as they are.
set(LS_WEB ${CMAKE_CURRENT_LIST_DIR}/tui/web)
set(LS_WEB_PAGE ${CMAKE_CURRENT_BINARY_DIR}/screen.html.gz)
idf_build_get_property(LS_PYTHON PYTHON)
add_custom_command(OUTPUT ${LS_WEB_PAGE}
    COMMAND ${LS_PYTHON} ${LS_WEB}/pack.py ${LS_WEB}/screen.html ${LS_WEB_PAGE}
    DEPENDS ${LS_WEB}/pack.py ${LS_WEB}/screen.html ${LS_WEB}/screen.js ${LS_WEB}/xterm-headless.js
    VERBATIM)
if(CONFIG_LS_RTERM_WEB)
target_add_binary_data(${COMPONENT_LIB} ${LS_WEB_PAGE} BINARY)
if(CONFIG_LS_PANEL_RUNTIME)
    foreach(asset lsfont.bin.gz dejavu-mono.woff2 dejavu-mono-bold.woff2)
        target_add_binary_data(${COMPONENT_LIB} ${LS_WEB}/${asset} BINARY)
    endforeach()
endif()
foreach(s 180 192 512)
    target_add_binary_data(${COMPONENT_LIB} ${LS_WEB}/icon-${s}.png BINARY)
endforeach()
endif()
if(CONFIG_LS_BOARD_T_DISPLAY_P4 OR CONFIG_LS_PANEL_RUNTIME)
    # CONFIG is available at registration time, not in IDF's early dependency scan.
    idf_component_optional_requires(PRIVATE cartocore console esp_timer mbedtls)
endif()

# -Wformat and the two pointer checks are turned back ON here, against the
# project-wide -Wno-format in the root CMakeLists.  That flag is there for
# ESP-IDF and the vendored trees - esp_log_color.h alone accounts for ten
# diagnostics, and with -Werror on 1840 of 1841 translation units it cannot
# simply be dropped - but it was covering this component too, which is how a
# %f handed an int in scr_subghz.c reached a device without the build saying
# a word.  Asking the whole build what these cost found fifteen, of which one
# was ours; none at all were in here, so switching them on is free today and
# is the point at which the next one gets caught.
target_compile_options(
    ${COMPONENT_LIB}
    PRIVATE
    $<$<COMPILE_LANGUAGE:C>:
        -Wformat
        -Wno-format-truncation
        -Wincompatible-pointer-types
        -Wint-conversion
    >
    $<$<COMPILE_LANGUAGE:CXX>:
        -Wformat
        -Wno-format-truncation
        -Wno-conversion-null
        -Wno-attributes
        -Wno-write-strings
    >
)

# Size build (CONFIG_COMPILER_OPTIMIZATION_SIZE): the screens are compiled for
# size, but what runs every frame keeps -O2 - the TUI renderer, fonts and
# glyphs, the dot canvas, waterfalls, the radio deck, the globe and MAP (its
# screen and the FIELD tile cache). -Os everywhere doubled UI-task CPU
# (6.6 -> 12 %); MAP left at -Os took 46 ms a frame where 2.16.4 took 8.
if(CONFIG_COMPILER_OPTIMIZATION_SIZE)
    file(GLOB LS_HOT_TUI ${CMAKE_CURRENT_LIST_DIR}/tui/tuilib/*.c
         ${CMAKE_CURRENT_LIST_DIR}/tui/lap3d/*.c)
    foreach(f ls_tui.c ls_tui_screen.c ls_tui_chrome.c ls_tui_ui.c ls_tui_touch.c ls_tui_inset.c
              ls_glyph.c ls_font_mono_11.c ls_font_mono_13.c ls_font_mono_14.c ls_font_mono_16.c ls_font_mono_24.c ls_font_cyr.c
              ls_font_list.c ls_text.c ls_map_ink.c ls_pixel_wf.c ls_waterfall.c
              ls_audio_analysis.c ls_audio_overview.c
              ls_audio_tools.c ls_audio_layers.c
              ls_wf_source.c ls_radio_panel.c ls_stroke.c ls_anim.c ls_globe.c
              ls_slide.c ls_slide_ui.c ls_slide_big.c ls_sheet.c ls_cartocore.c ls_theme.c ls_i18n.c ls_map.c screens/ext/scr_map.c ls_lap_api.c)
        list(APPEND LS_HOT_TUI ${CMAKE_CURRENT_LIST_DIR}/tui/${f})
    endforeach()
    set_source_files_properties(${LS_HOT_TUI} PROPERTIES COMPILE_OPTIONS "-O2;-mno-save-restore")
    if(CONFIG_LS_TDP4_UNIVERSAL)
        # Keep the renderer at -O2. Simple block layout avoids copying tails
        # between branches. Skip the first scheduling pass to reduce spills.
        set_property(SOURCE ${LS_HOT_TUI} APPEND PROPERTY COMPILE_OPTIONS
            -freorder-blocks-algorithm=simple -fno-schedule-insns)
        # Share register save/restore sequences in the surrounding UI code.
        set_property(SOURCE tui/ls_audio_overview.c tui/ls_audio_tools.c
            tui/ls_globe.c tui/ls_lap_api.c tui/ls_radio_panel.c tui/ls_slide_ui.c
            tui/ls_tui_screen.c tui/ls_tui_ui.c APPEND PROPERTY COMPILE_OPTIONS
            -msave-restore)
    endif()
endif()

# Keep both DMR transports and the complete native voice API in the image
# budget even while the card app only exposes receive. No LAP exports here.
if(CONFIG_LS_TDP4_UNIVERSAL)
    target_link_options(${COMPONENT_LIB} INTERFACE
        -Wl,-u,ls_dmr_voice_run -Wl,-u,star_dmr_voice_init
        -Wl,-u,star_dmr_voice_write -Wl,-u,star_dmr_voice_finish
        -Wl,-u,star_dmr_voice_abort -Wl,-u,star_dmr_voice_fault)
endif()

# Recursive APPS_C_SRCS includes lap3d; keep its public SDK header independent
# of any firmware screen. Emit stack evidence for the small-stack TUI caller.
file(GLOB LS_LAP3D ${CMAKE_CURRENT_LIST_DIR}/tui/lap3d/*.c)
set_property(SOURCE ${LS_LAP3D} APPEND PROPERTY COMPILE_OPTIONS
    -O2 -fstack-usage -Wdouble-promotion -Wfloat-conversion)
option(L3_PROFILE "Profile lap3d passes every 50 frames" OFF)
if(L3_PROFILE)
    set_property(SOURCE ${LS_LAP3D} APPEND PROPERTY COMPILE_DEFINITIONS L3_PROFILE)
endif()

# Weather snapshots change at most once a second on a stationary map.
# Keep the size optimisation here independent of the hot basemap loops.
if(NOT CONFIG_LS_APP_MODULES)
    set_property(SOURCE tui/wx/ls_wx.c tui/wx/ls_wx_worker.c tui/wx/ls_wx_layer.c
        APPEND PROPERTY COMPILE_OPTIONS -Os -msave-restore)
    if(CONFIG_COMPILER_OPTIMIZATION_PERF)
        set_property(SOURCE tui/screens/ext/scr_map.c tui/ls_cartocore.c tui/ls_map.c
            APPEND PROPERTY COMPILE_OPTIONS -msave-restore)
    endif()
endif()

# Optimize across the SDK/UI translation units without lowering the renderer's
# -O2 setting. This component has no object-specific linker placement rules.
# Keep the IRAM capture producer as an ordinary object, outside the LTO unit.
if((CONFIG_LS_BOARD_T_DISPLAY_P4 OR CONFIG_LS_BOARD_M5_COREP4X) AND CONFIG_COMPILER_OPTIMIZATION_SIZE)
    # Keep the legacy MAP loops at -O2. Share RISC-V register save and
    # restore sequences across the many screen and archive helpers.
    set_property(SOURCE tui/screens/ext/scr_map.c tui/ls_cartocore.c tui/ls_map.c
        APPEND PROPERTY COMPILE_OPTIONS -msave-restore)
    target_compile_options(${COMPONENT_LIB} PRIVATE -flto=auto)
    target_link_options(${COMPONENT_LIB} INTERFACE -flto=auto)
    # Texts without the up to 3 bytes behind each that let the next one start on a
    # multiple of four. Here at the link this reaches the texts of the LTO unit only.
    # As a compile option it would also take the alignment from every byte array, and
    # some of those are stacks and I/Q buffers.
    target_link_options(${COMPONENT_LIB} INTERFACE -malign-data=natural)
    set_property(SOURCE ${CMAKE_CURRENT_LIST_DIR}/tui/experiments/pager_iq_radio.c
        APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
    # A weak fallback definition stays outside the LTO unit: inside it, the
    # stub prevailed over the strong definition in a plain object (see the
    # top-level CMakeLists, 2.20.0 "mesh release").
    get_target_property(ls_apps_sources ${COMPONENT_LIB} SOURCES)
    foreach(ls_apps_source IN LISTS ls_apps_sources)
        if(ls_apps_source MATCHES "\\.(c|cpp)$")
            if(NOT IS_ABSOLUTE "${ls_apps_source}")
                set(ls_apps_source "${CMAKE_CURRENT_LIST_DIR}/${ls_apps_source}")
            endif()
            file(READ "${ls_apps_source}" ls_apps_text)
            if(ls_apps_text MATCHES "__attribute__\\(\\(weak\\)\\)[^;{]*\\{")
                set_property(SOURCE "${ls_apps_source}" APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
            endif()
        endif()
    endforeach()
endif()

# TRIAL: the DSI driver's own 2D-DMA copy (ls_slide_big.c).
if(CONFIG_LS_SWIPE_TRIAL)
    idf_component_get_property(ls_lcd_dir esp_lcd COMPONENT_DIR)
    target_include_directories(${COMPONENT_LIB} PRIVATE ${ls_lcd_dir}/priv_include)
endif()
