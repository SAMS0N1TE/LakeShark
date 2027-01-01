cmake_minimum_required(VERSION 3.5)

set(CMAKE_OBJECT_PATH_MAX 512)

set(CARTOCORE_DIR "$ENV{CARTOCORE_DIR}" CACHE PATH "CartoCore engine checkout (defaults to the vendored snapshot)")
# An empty setting means the snapshot in components/cartocore/upstream, which
# components/cartocore builds itself; only an external checkout adds its own
# component directory.
set(_ls_cc_external FALSE)
if(CARTOCORE_DIR)
    set(_ls_cc_external TRUE)
else()
    set(CARTOCORE_DIR "${CMAKE_CURRENT_LIST_DIR}/components/cartocore/upstream")
endif()

# Local CartoCore bench: discover the engine only for the T-Display-P4 profile.
set(_ls_p4_profile "${SDKCONFIG_DEFAULTS}")
if(DEFINED SDKCONFIG AND EXISTS "${SDKCONFIG}")
    file(STRINGS "${SDKCONFIG}" _ls_p4_board REGEX "^CONFIG_LS_BOARD_T_DISPLAY_P4=y$")
endif()
if(_ls_p4_profile MATCHES "t_display_p4.defaults" OR _ls_p4_board)
    if(NOT EXISTS "${CARTOCORE_DIR}/include/cartocore/render.h" OR NOT EXISTS "${CARTOCORE_DIR}/components")
        message(FATAL_ERROR "CartoCore missing: set -DCARTOCORE_DIR=<engine checkout> or the CARTOCORE_DIR environment variable")
    endif()
    if(_ls_cc_external)
        list(APPEND EXTRA_COMPONENT_DIRS "${CARTOCORE_DIR}/components")
    endif()
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

set(EXCLUDE_COMPONENTS chmorgan__esp-libhelix-mp3)

set(CXX_COMPILE_OPTIONS
    -Wno-deprecated-enum-enum-conversion
    -Wno-write-strings
)

add_compile_options(
    -Wno-format
    -Wno-unused-variable
    -Wno-missing-field-initializers
    -Wno-unused-but-set-variable
    -Wno-cast-function-type
    -Wno-ignored-qualifiers
)

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-deprecated-enum-enum-conversion")

set(LS_PRODUCT_VERSION "3.7.2")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/ls_build_identity.cmake")
set(PROJECT_VER "${LS_PRODUCT_VERSION}")
set(LS_PROJECT_VERSION "3.7.2")
project(lakeshark VERSION ${LS_PROJECT_VERSION})

# IDF 5.5 ships FatFs with exFAT off. 64 GB and larger cards come formatted
# exFAT and failed to mount (FatFs 13, "no readable filesystem").
include("${CMAKE_CURRENT_LIST_DIR}/app-sdk/native/waveshare_p4_sd/fatfs-exfat.cmake")

# The selected task-only components use LTO; the SDK's unconditional driver flag
# suppresses the linker plugin even when a later -flto is present. Keep the
# cache-disabled and driver placement unchanged.
if((CONFIG_LS_BOARD_T_DISPLAY_P4 OR CONFIG_LS_BOARD_M5_COREP4X) AND CONFIG_COMPILER_OPTIMIZATION_SIZE)
    get_target_property(ls_app_link_options ${CMAKE_PROJECT_NAME}.elf LINK_OPTIONS)
    list(REMOVE_ITEM ls_app_link_options "-fno-lto")
    set_property(TARGET ${CMAKE_PROJECT_NAME}.elf PROPERTY LINK_OPTIONS ${ls_app_link_options})
endif()

# Selective placement avoids moving the whole FreeRTOS kernel back to SRAM.
# Both task lookups in panic_crumb's IRAM tick hook and the flash IPC scheduler
# handoff must remain executable when the other core suspends shared cache.
if(CONFIG_IDF_TARGET_ESP32P4 AND CONFIG_FREERTOS_PLACE_FUNCTIONS_INTO_FLASH)
    idf_component_get_property(ls_freertos_dir freertos COMPONENT_DIR)
    idf_component_get_property(ls_freertos_lib freertos COMPONENT_LIB)
    foreach(ls_cache_safe_source
            "${ls_freertos_dir}/FreeRTOS-Kernel/tasks.c"
            "${ls_freertos_dir}/FreeRTOS-Kernel/portable/riscv/port.c")
        set_property(SOURCE "${ls_cache_safe_source}"
            TARGET_DIRECTORY ${ls_freertos_lib} APPEND PROPERTY COMPILE_OPTIONS
            "-include${CMAKE_CURRENT_LIST_DIR}/main/ls_freertos_cache_safe.h")
    endforeach()
endif()

include("${CMAKE_CURRENT_LIST_DIR}/cmake/ls_spiffs_tune.cmake")

if(CONFIG_IDF_TARGET_ESP32P4 AND CONFIG_USB_HOST_DWC_DMA_CAP_MEMORY_IN_PSRAM)
    idf_component_get_property(ls_usb_dir usb COMPONENT_DIR)
    idf_component_get_property(ls_usb_lib usb COMPONENT_LIB)
    set_property(SOURCE "${ls_usb_dir}/hcd_dwc.c"
        TARGET_DIRECTORY ${ls_usb_lib} APPEND PROPERTY COMPILE_OPTIONS
        "-include${CMAKE_CURRENT_LIST_DIR}/components/lakeshark/board/ls_usb_descriptors.h")
endif()

# Printing over USB Serial/JTAG must not eat what is being received. The
# finished image is searched for the old way of writing the register, so an
# SDK update cannot bring it back.
if(CONFIG_IDF_TARGET_ESP32P4)
    foreach(ls_usj_user "esp_driver_usb_serial_jtag/src/usb_serial_jtag.c" "esp_driver_usb_serial_jtag/src/usb_serial_jtag_vfs.c"
            "esp_system/panic.c" "esp_gdbstub/src/gdbstub_transport.c")
        string(REGEX REPLACE "/.*" "" ls_usj_component "${ls_usj_user}")
        if(TARGET __idf_${ls_usj_component})
            set_property(SOURCE "$ENV{IDF_PATH}/components/${ls_usj_user}"
                TARGET_DIRECTORY __idf_${ls_usj_component} APPEND PROPERTY COMPILE_OPTIONS
                "-include${CMAKE_CURRENT_LIST_DIR}/cmake/ls_usj_txfifo.h")
        endif()
    endforeach()
    # and a late USB beat must not read as "unplugged"
    set_property(SOURCE "$ENV{IDF_PATH}/components/esp_driver_usb_serial_jtag/src/usb_serial_jtag_connection_monitor.c"
        TARGET_DIRECTORY __idf_esp_driver_usb_serial_jtag APPEND PROPERTY COMPILE_OPTIONS
        "-include${CMAKE_CURRENT_LIST_DIR}/cmake/ls_usj_sof.h")
    add_custom_command(TARGET ${CMAKE_PROJECT_NAME}.elf POST_BUILD
        COMMAND ${PYTHON} "${CMAKE_CURRENT_LIST_DIR}/cmake/ls_usj_check.py" "${CMAKE_OBJDUMP}" "$<TARGET_FILE:${CMAKE_PROJECT_NAME}.elf>"
        VERBATIM)
endif()

if(CONFIG_APP_PROJECT_VER_FROM_CONFIG OR CONFIG_APP_EXCLUDE_PROJECT_VER_VAR)
    message(FATAL_ERROR "LakeShark build identity requires project version override/exclusion disabled")
endif()
set(_ls_identity_header "${CMAKE_BINARY_DIR}/generated/ls_build_identity.h")
ls_identity_write_header("${_ls_identity_header}" "${PROJECT_VER}")
add_custom_target(ls_refresh_build_identity
    COMMAND "${CMAKE_COMMAND}"
        "-DLS_IDENTITY_SOURCE=${CMAKE_SOURCE_DIR}"
        "-DLS_IDENTITY_PRODUCT=${LS_PRODUCT_VERSION}"
        "-DLS_IDENTITY_HEADER=${_ls_identity_header}"
        "-DLS_IDENTITY_METADATA=${CMAKE_BINARY_DIR}/project_description.json"
        "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
        -P "${CMAKE_SOURCE_DIR}/cmake/ls_refresh_identity.cmake"
    BYPRODUCTS "${_ls_identity_header}"
    VERBATIM)
add_dependencies(__idf_esp_app_format ls_refresh_build_identity)
target_compile_options(__idf_esp_app_format PRIVATE -include "${_ls_identity_header}")

# libssh (the SSH viewer) takes its memory from PSRAM; see cmake/ls_psram_malloc.h.
if(TARGET __idf_david-cermak__libssh)
    target_compile_options(__idf_david-cermak__libssh PRIVATE -include "${CMAKE_SOURCE_DIR}/cmake/ls_psram_malloc.h")
endif()

# Cold ESP-IDF libraries build for size. The project default is -O2
# (CONFIG_COMPILER_OPTIMIZATION_PERF) for the radio, audio and render paths;
# none of these sit in a timing-critical loop, and -Os gives the same
# behaviour in less flash. The options come after the global -O2, so they win.
# Placement attributes (IRAM_ATTR and friends) are not touched by -Os.
set(LS_SIZE_OPT_COMPONENTS
    bt lwip esp_netif esp_http_client esp_http_server tcp_transport esp-tls
    console nvs_flash espcoredump spiffs json http_parser
    espressif__esp_hosted)
foreach(ls_cold_comp IN LISTS LS_SIZE_OPT_COMPONENTS)
    idf_component_get_property(ls_cold_lib ${ls_cold_comp} COMPONENT_LIB)
    if(ls_cold_lib)
        get_target_property(ls_cold_type ${ls_cold_lib} TYPE)
        if(NOT ls_cold_type STREQUAL "INTERFACE_LIBRARY")
            target_compile_options(${ls_cold_lib} PRIVATE -Os)
        endif()
    endif()
endforeach()

# C++ exceptions stay on (CONFIG_COMPILER_CXX_EXCEPTIONS) for the one place
# that catches: speech_engine.cpp catches std::bad_alloc out of klatt_tts.
# The C++ in these components never catches, so an exception thrown there
# ends in std::terminate either way; without unwind tables and landing pads
# they are about 30 KB smaller. ezpwd (P25 Phase II Reed-Solomon) is built
# with EZPWD_NO_EXCEPTS: its checks (a constant table, codeword sizes fixed
# by P25) abort or return an error where they would have thrown.
set(LS_NO_EXCEPT_COMPONENTS
    main meshcore imbe_vocoder p25_phase2 chmorgan__esp-audio-player nvs_flash)
foreach(ls_ne_comp IN LISTS LS_NO_EXCEPT_COMPONENTS)
    idf_component_get_property(ls_ne_lib ${ls_ne_comp} COMPONENT_LIB)
    if(ls_ne_lib)
        target_compile_options(${ls_ne_lib} PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>)
    endif()
endforeach()

# Size build: the code compiled for size also calls shared register
# save/restore routines (libgcc millicode, linked into IRAM by IDF) in place
# of inline prologues and epilogues: about 3% less code for a few cycles per
# call. The per-frame, DSP and radio files keep -O2 and add -mno-save-restore
# (components/apps and components/lakeshark CMakeLists.txt). The IDF list is
# LS_SIZE_OPT_COMPONENTS above; the audio decoders, klatt_tts and the vocoders
# are left alone.
if(CONFIG_COMPILER_OPTIMIZATION_SIZE)
    set(LS_SAVE_RESTORE_COMPONENTS apps lakeshark main meshcore ${LS_SIZE_OPT_COMPONENTS})
    foreach(ls_sr_comp IN LISTS LS_SAVE_RESTORE_COMPONENTS)
        idf_component_get_property(ls_sr_lib ${ls_sr_comp} COMPONENT_LIB)
        if(ls_sr_lib)
            get_target_property(ls_sr_type ${ls_sr_lib} TYPE)
            if(NOT ls_sr_type STREQUAL "INTERFACE_LIBRARY")
                target_compile_options(${ls_sr_lib} PRIVATE -msave-restore)
            endif()
        endif()
    endforeach()
    # More cold libraries, none on a sample or frame path: TLS and
    # certificates (handshakes, OTA), the FAT and VFS layers (file calls, not
    # the SD transfers underneath), OTA partition writes, and the text packs.
    # mbedtls builds three CMake targets of its own beside the IDF wrapper.
    set(LS_SAVE_RESTORE_MORE fatfs vfs wear_levelling app_update esp_https_ota
        esp_partition ls_textpack mbedtls)
    foreach(ls_sr_comp IN LISTS LS_SAVE_RESTORE_MORE)
        idf_component_get_property(ls_sr_lib ${ls_sr_comp} COMPONENT_LIB)
        if(ls_sr_lib)
            get_target_property(ls_sr_type ${ls_sr_lib} TYPE)
            if(NOT ls_sr_type STREQUAL "INTERFACE_LIBRARY")
                target_compile_options(${ls_sr_lib} PRIVATE -msave-restore)
            endif()
        endif()
    endforeach()
    foreach(ls_sr_lib mbedcrypto mbedx509 mbedtls)
        if(TARGET ${ls_sr_lib})
            target_compile_options(${ls_sr_lib} PRIVATE -msave-restore)
        endif()
    endforeach()
endif()

# esp_hosted's protobuf-c tables name every message, field and enum value,
# about 40 KB of strings. Nothing reads them: packing goes by number and
# protobuf-c's unpack error macro is built empty. The library compiles a copy
# with the names blank (cmake/ls_pb_strip_names.py); the RpcId value names
# stay, because rpc_core.c logs them on a timeout. The messages of parts that
# are switched off have no code either; only the table of all messages names
# them, 11 KB of descriptions.
idf_component_get_property(ls_hosted_lib espressif__esp_hosted COMPONENT_LIB)
if(ls_hosted_lib)
    get_target_property(ls_hosted_srcs ${ls_hosted_lib} SOURCES)
    list(FILTER ls_hosted_srcs INCLUDE REGEX "/esp_hosted_rpc\\.pb-c\\.c$")
    list(LENGTH ls_hosted_srcs ls_pb_n)
    if(ls_pb_n EQUAL 1)
        list(GET ls_hosted_srcs 0 ls_pb_src)
        set(ls_pb_tool "${CMAKE_CURRENT_LIST_DIR}/cmake/ls_pb_strip_names.py")
        set(ls_pb_out "${CMAKE_BINARY_DIR}/ls_hosted/esp_hosted_rpc.pb-c.c")
        idf_build_get_property(ls_python PYTHON)
        set(ls_pb_unused)
        if(NOT CONFIG_ESP_WIFI_REMOTE_EAP_ENABLED)
            list(APPEND ls_pb_unused "eap_\\w+|wifi_sta_enterprise_\\w+|wifi_set_okc_support")
        endif()
        if(NOT CONFIG_ESP_HOSTED_ENABLE_DPP)
            list(APPEND ls_pb_unused "(?:supp|wifi)_dpp_\\w+")
        endif()
        if(NOT CONFIG_ESP_HOSTED_ENABLE_ITWT)
            list(APPEND ls_pb_unused "wifi_sta_i?twt_\\w+")
        endif()
        if(NOT CONFIG_ESP_HOSTED_ENABLE_GPIO_EXPANDER)
            list(APPEND ls_pb_unused "gpio_\\w+")
        endif()
        if(NOT CONFIG_ESP_HOSTED_CP_EXT_COEX)
            list(APPEND ls_pb_unused "ext_coex")
        endif()
        list(JOIN ls_pb_unused "|" ls_pb_unused)
        set(ls_pb_name_mode)
        if(CONFIG_LS_TDP4_UNIVERSAL AND CONFIG_COMPILER_OPTIMIZATION_SIZE)
            set(ls_pb_name_mode --compact-ids)
            target_compile_definitions(${ls_hosted_lib} PRIVATE LS_HOSTED_COMPACT_RPC_NAMES=64)
        endif()
        execute_process(COMMAND ${ls_python} ${ls_pb_tool} ${ls_pb_src} ${ls_pb_out}
                rpc_id__enum_values_by_number "${ls_pb_unused}" ${ls_pb_name_mode}
            RESULT_VARIABLE ls_pb_rc)
        if(NOT ls_pb_rc EQUAL 0)
            message(FATAL_ERROR "ls_pb_strip_names.py failed on ${ls_pb_src}")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ls_pb_tool} ${ls_pb_src})
        get_target_property(ls_hosted_all ${ls_hosted_lib} SOURCES)
        list(TRANSFORM ls_hosted_all REPLACE "^.*/esp_hosted_rpc\\.pb-c\\.c$" "${ls_pb_out}")
        set_property(TARGET ${ls_hosted_lib} PROPERTY SOURCES ${ls_hosted_all})
    endif()
endif()

# IDF writes down at every start how to bring the clocks back after a light
# sleep that switches the chip's top half off. Nothing here sleeps, and nothing
# in the image asks for that record: 10.6 KB of code for a list never made.
if(NOT CONFIG_PM_ENABLE)
    idf_component_get_property(ls_hw_lib esp_hw_support COMPONENT_LIB)
    get_target_property(ls_hw_all ${ls_hw_lib} SOURCES)
    list(FILTER ls_hw_all EXCLUDE REGEX "/sleep_clock\\.c$")
    set_property(TARGET ${ls_hw_lib} PROPERTY SOURCES ${ls_hw_all})
endif()

# The codec library knows three I2S modes, the boards use one (cmake/ls_i2s_std_only.h).
idf_component_get_property(ls_codec_lib espressif__esp_codec_dev COMPONENT_LIB)
if(ls_codec_lib)
    target_compile_options(${ls_codec_lib} PRIVATE "SHELL:-include \"${CMAKE_CURRENT_LIST_DIR}/cmake/ls_i2s_std_only.h\"")
endif()

# libssh's 109 KB curve table, one byte a limb (cmake/ls_ge25519_pack.py): 82 KB
# back, for the board whose image holds every app.
if(CONFIG_LS_BOARD_M5_COREP4X AND TARGET __idf_david-cermak__libssh)
    idf_component_get_property(ls_ssh_lib david-cermak__libssh COMPONENT_LIB)
    get_target_property(ls_ssh_all ${ls_ssh_lib} SOURCES)
    set(ls_ge_src ${ls_ssh_all})
    list(FILTER ls_ge_src INCLUDE REGEX "/ge25519\\.c$")
    list(LENGTH ls_ge_src ls_ge_n)
    if(NOT ls_ge_n EQUAL 1)
        message(FATAL_ERROR "libssh: ge25519.c not found once in its sources")
    endif()
    get_filename_component(ls_ge_src "${ls_ge_src}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}/managed_components/david-cermak__libssh")
    set(ls_ge_tool "${CMAKE_CURRENT_LIST_DIR}/cmake/ls_ge25519_pack.py")
    set(ls_ge_out "${CMAKE_BINARY_DIR}/ls_libssh/ge25519.c")
    idf_build_get_property(ls_python PYTHON)
    execute_process(COMMAND ${ls_python} ${ls_ge_tool} ${ls_ge_src} ${ls_ge_out} RESULT_VARIABLE ls_ge_rc)
    if(NOT ls_ge_rc EQUAL 0)
        message(FATAL_ERROR "ls_ge25519_pack.py failed on ${ls_ge_src}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ls_ge_tool} ${ls_ge_src})
    list(TRANSFORM ls_ssh_all REPLACE "^.*/ge25519\\.c$" "${ls_ge_out}")
    set_property(TARGET ${ls_ssh_lib} PROPERTY SOURCES ${ls_ssh_all})
endif()

idf_component_get_property(ls_p2_lib p25_phase2 COMPONENT_LIB)
if(ls_p2_lib)
    target_compile_definitions(${ls_p2_lib} PRIVATE EZPWD_NO_EXCEPTS)
endif()

# --wrap reaches only a name that is still open when the linker looks. With caller and function both
# in the shared optimizer the call can be closed by then, and which ones are changes with every build:
# the two Bluetooth guards of main/ were in no image from 2.20.0 on. So either the callers name the
# guard, as here, or the file that defines the function stays out (ls_hci_cmd, ls_ecdsa below).
# bench/tools/wrap_check.py refuses anything else before the link.
if(NOT CONFIG_LS_LR2021_ONLY)
    # An error on a dongle's stream restarted the board: components/lakeshark/radio/usb_chan_guard.h
    idf_component_get_property(ls_usb_lib usb COMPONENT_LIB)
    idf_component_get_property(ls_usb_dir usb COMPONENT_DIR)
    set_property(SOURCE "${ls_usb_dir}/hcd_dwc.c" TARGET_DIRECTORY ${ls_usb_lib} APPEND PROPERTY
        COMPILE_DEFINITIONS usb_dwc_hal_chan_decode_intr=ls_usb_chan_decode_intr)
endif()
if(CONFIG_LS_BLE_HEAD)
    idf_component_get_property(ls_hosted_dir espressif__esp_hosted COMPONENT_DIR)
    set_property(SOURCE "${ls_hosted_dir}/host/drivers/transport/sdio/sdio_drv.c"
        TARGET_DIRECTORY ${ls_hosted_lib} APPEND PROPERTY COMPILE_DEFINITIONS hci_rx_handler=__wrap_hci_rx_handler)
    foreach(ls_caller api/src/esp_hosted_api.c drivers/bt/vhci_drv.c)
        set_property(SOURCE "${ls_hosted_dir}/host/${ls_caller}" TARGET_DIRECTORY ${ls_hosted_lib}
            APPEND PROPERTY COMPILE_DEFINITIONS transport_drv_reconfigure=__wrap_transport_drv_reconfigure)
    endforeach()
    idf_component_get_property(ls_bt_lib bt COMPONENT_LIB)
    idf_component_get_property(ls_bt_dir bt COMPONENT_DIR)
    set_property(SOURCE "${ls_bt_dir}/host/nimble/nimble/nimble/host/src/ble_hs_hci_evt.c"
        TARGET_DIRECTORY ${ls_bt_lib} APPEND PROPERTY COMPILE_DEFINITIONS ble_gap_rx_adv_report=__wrap_ble_gap_rx_adv_report)
endif()
if(CMAKE_GENERATOR MATCHES "Ninja" AND EXISTS "${CMAKE_SOURCE_DIR}/bench/tools/wrap_check.py")
    idf_build_get_property(ls_python PYTHON)
    add_custom_target(ls_wrap_sources COMMAND "${ls_python}" -I "${CMAKE_SOURCE_DIR}/bench/tools/wrap_check.py"
        --sources "${CMAKE_BINARY_DIR}" COMMENT "Can the optimizer take a guard away" VERBATIM)
    add_dependencies(${CMAKE_PROJECT_NAME}.elf ls_wrap_sources)
endif()

if((CONFIG_LS_BOARD_T_DISPLAY_P4 OR CONFIG_LS_BOARD_M5_COREP4X) AND CONFIG_COMPILER_OPTIMIZATION_SIZE)
    # Protocol/TLS task code has no noflash linker mappings. Keep the hosted
    # wake ISR outside LTO; no USB, SPI, kernel, DMA or cache-off code joins it.
    target_compile_options(${ls_hosted_lib} PRIVATE -flto=auto)
    idf_component_get_property(ls_hosted_dir espressif__esp_hosted COMPONENT_DIR)
    set_property(SOURCE "${ls_hosted_dir}/host/drivers/power_save/power_save_drv.c"
        TARGET_DIRECTORY ${ls_hosted_lib} APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
    foreach(ls_tls_lib mbedcrypto mbedx509 mbedtls)
        if(TARGET ${ls_tls_lib})
            target_compile_options(${ls_tls_lib} PRIVATE -flto=auto)
        endif()
    endforeach()
    # ls_ecdsa: the SDK wraps its four checks of a signature, to do them in the P4's hardware.
    idf_component_get_property(ls_tls_dir mbedtls COMPONENT_DIR)
    if(TARGET mbedcrypto)
        set_property(SOURCE "${ls_tls_dir}/mbedtls/library/ecdsa.c"
            TARGET_DIRECTORY mbedcrypto APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
    endif()
    foreach(ls_protocol_comp esp_http_client esp_http_server esp-tls tcp_transport
            http_parser json nvs_flash)
        idf_component_get_property(ls_protocol_lib ${ls_protocol_comp} COMPONENT_LIB)
        target_compile_options(${ls_protocol_lib} PRIVATE -flto=auto)
    endforeach()
    # These board settings leave lwIP's noflash mappings inactive.
    if(NOT CONFIG_LWIP_IRAM_OPTIMIZATION AND NOT CONFIG_LWIP_EXTRA_IRAM_OPTIMIZATION
            AND NOT CONFIG_VFS_SELECT_IN_RAM)
        idf_component_get_property(ls_lwip_lib lwip COMPONENT_LIB)
        target_compile_options(${ls_lwip_lib} PRIVATE -flto=auto)
    endif()
    if(CONFIG_BT_CONTROLLER_DISABLED)
        idf_component_get_property(ls_bt_lib bt COMPONENT_LIB)
        target_compile_options(${ls_bt_lib} PRIVATE -flto=auto)
        idf_component_get_property(ls_bt_dir bt COMPONENT_DIR)
        foreach(ls_bt_iram hal_uart nimble_port os_msys_init)
            set_property(SOURCE "${ls_bt_dir}/host/nimble/nimble/porting/nimble/src/${ls_bt_iram}.c"
                TARGET_DIRECTORY ${ls_bt_lib} APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
        endforeach()
        # ls_hci_cmd: ble_link_legacy.c stands in front of ble_hs_hci_cmd_tx, which eight files call.
        set_property(SOURCE "${ls_bt_dir}/host/nimble/nimble/nimble/host/src/ble_hs_hci.c"
            TARGET_DIRECTORY ${ls_bt_lib} APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
        foreach(ls_bt_iram common/hci_log/bt_hci_log.c porting/mem/bt_osi_mem.c
                common/ble_log/ble_log_spi_out.c common/ble_log/ble_log_uhci_out.c)
            set_property(SOURCE "${ls_bt_dir}/${ls_bt_iram}"
                TARGET_DIRECTORY ${ls_bt_lib} APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
        endforeach()
    endif()
    # Decoder/DSP and task-level service code can optimize with the SDK that
    # calls it. Hardware board/radio sources remain ordinary objects. Exclude
    # any source declaring an IRAM entry point from this optimization unit.
    idf_component_get_property(ls_decoder_lib lakeshark COMPONENT_LIB)
    get_target_property(ls_decoder_sources ${ls_decoder_lib} SOURCES)
    foreach(ls_decoder_source IN LISTS ls_decoder_sources)
        if(ls_decoder_source MATCHES "/(apps|dsp|core)/.*\\.(c|cpp)$")
            file(READ "${ls_decoder_source}" ls_decoder_text)
            # A weak fallback definition (an attribute reaching a body before
            # any ';') must stay outside: inside the LTO unit it prevailed over
            # the strong one in a plain object, so rec_watch_runtime.c's
            # always-true ls_mesh_radio_hold stub answered for MeshCore and no
            # hold was ever registered (2.20.0 candidate: every LR app waited
            # on "mesh release").
            if(NOT ls_decoder_text MATCHES "IRAM_ATTR|\\.iram|LS_COLD_BEGIN" AND
               NOT ls_decoder_text MATCHES "__attribute__\\(\\(weak\\)\\)[^;{]*\\{")
                set_property(SOURCE "${ls_decoder_source}" TARGET_DIRECTORY ${ls_decoder_lib}
                    APPEND PROPERTY COMPILE_OPTIONS -flto=auto)
            endif()
        endif()
    endforeach()
endif()
