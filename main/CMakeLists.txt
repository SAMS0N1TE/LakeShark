if(CONFIG_LS_BLE_HEAD)
    set(LS_HID_WEAK_SRC "")
    if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/../components/apps/tui/ls_input.c")
        set(LS_HID_WEAK_SRC ble_hid_input_weak.c)
    endif()
    set(LS_BLE_SRC ble_link.c ble_link_core.c ble_link_observer.c ble_link_host_task.c ble_hci_rx_guard.c
        ble_lap_client.c ble_lap_peripheral.c ble_hid.c ble_hid_report.c ble_hid_input.c ${LS_HID_WEAK_SRC})
    set(LS_BLE_REQ bt)
else()
    set(LS_BLE_SRC ble_link_stub.c ble_link_core.c)
    set(LS_BLE_REQ "")
endif()

# bt is named outright: IDF resolves requirements before Kconfig values exist,
# so ${LS_BLE_REQ} is empty in that pass.
# Optional private extensions, compiled only when this tree has them.
# Deleting the file is the whole removal -
# compact_ui.cpp reaches it through __has_include and needs no edit.
set(LS_PRIVATE_SRC "")
if(EXISTS ${CMAKE_CURRENT_LIST_DIR}/private_console.cpp)
    list(APPEND LS_PRIVATE_SRC private_console.cpp)
endif()

# Sources kept as firmware modules (components/apps/modules/modules.json)
# leave the image here; build_modules.py compiles them.
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/ls_modules.cmake)
set(LS_CONSOLE_SRC ${CMAKE_CURRENT_LIST_DIR}/sx1262_console.cpp)
ls_modules_filter(LS_CONSOLE_SRC "main/")

idf_component_register(
    SRCS headless_main.c compact_ui.cpp ${LS_CONSOLE_SRC} ${LS_PRIVATE_SRC} ls_wifi.c ls_wifi_sta_core.c ls_wireless.c ls_sweep_runtime.c ls_ota.c ls_fetch.c ls_packs.c ls_p25_packs.c ls_hub.c ls_official.c ls_report.c ls_locker.c ls_chat.c ls_c6_update.c ls_c6_core.c ls_hosted_promisc.c ls_hosted_sdr.c flipper_link.c flipper_link_telemetry.c flipper_link_aux.c ${LS_BLE_SRC} bsod.c ls_hosted_board.c panic_crumb.c coredump_fit.c ls_vfprintf.c cache_sync_lock.c console_lock.c console_fast.c ls_console_text.c ls_cast.c ls_netcon.c tab5_diag.c
    INCLUDE_DIRS .
    PRIV_REQUIRES ls_textpack console esp_driver_uart esp_driver_gpio esp_timer lakeshark apps meshcore espressif__esp_hosted
                  esp_eth esp_netif lwip esp_driver_jpeg esp_event esp_http_client app_update esp_app_format mbedtls nvs_flash spi_flash bt ${LS_BLE_REQ})

target_sources(${COMPONENT_LIB} PRIVATE ls_eth.c ls_eth_perf.c ls_lr_bridge.c lr2021_bridge.c ls_sigid_lr.c ls_sigid_live.c ls_sigid_ctx.c)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u sigid_board_context")

target_sources(${COMPONENT_LIB} PRIVATE ls_chandb_board.c ls_chandb_console.c)

# The apps component's radio picker reads the wireless snapshot, and the
# headless main code does not, so the linker would pass main before
# anything asked for it.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u ls_wireless_get")
# The same for the services apps call: the downloader and the data packs.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u ls_fetch_start" "-u ls_packs_get_here"
    "-u ls_report_send" "-u ls_locker_pair" "-u ls_chat_join" "-u ls_official_sign_request")
# Official build key: a private build input outside this tree (core/ls_official.h). The header is
# remade in the build folder on every build and changes only when the key does; with no key file it
# says community build.
set(LS_OFFICIAL_DIR "${CMAKE_BINARY_DIR}/ls_official")
file(MAKE_DIRECTORY "${LS_OFFICIAL_DIR}")
add_custom_target(ls_official_key
    COMMAND ${CMAKE_COMMAND} "-DOUT=${LS_OFFICIAL_DIR}/ls_build_key.h" -P "${CMAKE_CURRENT_LIST_DIR}/ls_official_key.cmake"
    BYPRODUCTS "${LS_OFFICIAL_DIR}/ls_build_key.h"
    COMMENT "Build key (official or community)" VERBATIM)
add_dependencies(${COMPONENT_LIB} ls_official_key)
target_include_directories(${COMPONENT_LIB} PRIVATE "${LS_OFFICIAL_DIR}")
idf_component_get_property(LS_HOSTED_DIR espressif__esp_hosted COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE
    "${LS_HOSTED_DIR}/host/port/esp/freertos/include")
# console_lock.c: TERMINAL runs commands beside the UART REPL, and
# esp_console_run keeps the line in one shared buffer.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_console_run")
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u __wrap_esp_console_run")

# ls_console_text.c: command help written as LS_TXT(...) is a text-pack tag
# where components/ls_textpack packs (same condition as there); the wrapper hands
# the console the text.
if(CONFIG_LS_BOARD_T_DISPLAY_P4 OR CONFIG_LS_PANEL_RUNTIME)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_console_cmd_register")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u __wrap_esp_console_cmd_register")
endif()

# newlib's time zone code asks for siscanf, the scanner without floats: 6.8 KB
# beside the full one that sscanf already brings. The full one answers for both.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--defsym=siscanf=sscanf")

# The same for sniprintf, which only strftime calls: 7.2 KB. It costs a caller of
# strftime about 210 B more stack.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--defsym=sniprintf=snprintf")

# printf to a FILE through the formatter of snprintf (ls_vfprintf.c): 10.7 KB. newlib's own
# has to be answered for before its library is searched.
set_source_files_properties(ls_vfprintf.c PROPERTIES COMPILE_OPTIONS -fno-lto)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,-u,_vfprintf_r")

# panic_crumb.c notes each core's trap frame before IDF's panic handler runs.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=panicHandler"
    "-Wl,--wrap=xt_unhandled_exception")

# coredump_fit.c leaves out the tasks a 64 KB dump has no room for; without it
# IDF saves nothing when they do not all fit.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=xTaskGetNext")

# cache_sync_lock.c serialises every address-range cache operation, as
# ESP-IDF 5.5.4 does and 5.4.3 does not.
if("${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}.${IDF_VERSION_PATCH}" VERSION_LESS "5.5.4")
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=cache_hal_invalidate_addr"
        "-Wl,--wrap=cache_hal_writeback_addr")
    # Nothing else names its functions, so pull in the archive member by hand.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u __wrap_cache_hal_invalidate_addr"
        "-u __wrap_cache_hal_writeback_addr")
endif()
# ...and the ROM's whole data cache writeback, which the ELF loader calls
# unlocked (and with a bad map) on every module and app link.
if(CONFIG_IDF_TARGET_ESP32P4)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=Cache_WriteBack_All")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u __wrap_Cache_WriteBack_All")
endif()

if(CONFIG_LS_BLE_HEAD)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=hci_rx_handler"
        "-Wl,--wrap=transport_drv_reconfigure")
endif()

# Format checking back on for main/, against the project-wide -Wno-format.
# This is where the console commands live, and a console command is almost
# entirely printf.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wformat -Wno-format-truncation)

# The storage partition is also the internal app storage: with firmware
# modules its image is spiffs/ plus apps/<id>.lsm, staged by build_modules.py.
if(CONFIG_LS_APP_MODULES)
    spiffs_create_partition_image(storage ${CMAKE_BINARY_DIR}/storage_root FLASH_IN_PROJECT DEPENDS ls_modules_gen)
elseif(CONFIG_LS_C6_IMAGE_IN_STORAGE)
    # spiffs/ plus the C6 radio firmware, for a C6 that left the factory with
    # another ESP-Hosted build (ls_c6_update.c reads /spiffs/c6/ls_c6_net.bin).
    set(ls_storage_dir ${CMAKE_BINARY_DIR}/storage_c6)
    file(REMOVE_RECURSE ${ls_storage_dir})
    file(COPY ${CMAKE_CURRENT_LIST_DIR}/../spiffs/ DESTINATION ${ls_storage_dir})
    file(MAKE_DIRECTORY ${ls_storage_dir}/c6)
    file(COPY_FILE ${CMAKE_CURRENT_LIST_DIR}/../c6_firmware/net/network_adapter.bin
         ${ls_storage_dir}/c6/ls_c6_net.bin)
    spiffs_create_partition_image(storage ${ls_storage_dir} FLASH_IN_PROJECT)
else()
    spiffs_create_partition_image(storage ../spiffs FLASH_IN_PROJECT)
endif()

if(CONFIG_LS_BLE_HEAD)
    target_sources(${COMPONENT_LIB} PRIVATE ble_link_legacy.c)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=ble_hs_hci_cmd_tx" "-Wl,--wrap=ble_gap_rx_adv_report")
endif()
