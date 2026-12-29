# C6_BOARD: tdp4 (default) or corep4x. C6_PROOF=1: the image that only reads.
set(need esp-serial-flasher esp_driver_i2c esp_driver_gpio esp_driver_sdmmc esp_hw_support esp_timer mbedtls)
if(C6_PROOF)
    idf_component_register(SRCS c6_proof.c c6_inspect.c c6_port.c INCLUDE_DIRS . REQUIRES ${need})
    # Two ways to change something stay in the library's reading part: registers,
    # to ask the flash for its size, and a flash begin for the ESP8266. The proof
    # needs neither, so both are closed at the link (c6_proof.c).
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=loader_write_reg_cmd" "-Wl,--wrap=loader_flash_begin_cmd")
else()
    set(fw "${CMAKE_CURRENT_LIST_DIR}/../../c6_firmware")
    if(C6_RECOVER)
        if(NOT C6_BOARD STREQUAL "tdp4")
            message(FATAL_ERROR "Recovery requires a physical C6 BOOT button")
        endif()
        set(net "${fw}/net")
    else()
        set(net "${fw}")
    endif()
    idf_component_register(SRCS c6_setup.c c6_port.c INCLUDE_DIRS . REQUIRES ${need}
        EMBED_FILES "${fw}/bootloader.bin" "${fw}/partition-table.bin"
                    "${fw}/ota_data_initial.bin" "${net}/network_adapter.bin")
    if(C6_RECOVER)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE C6_RECOVER=1)
    endif()
endif()
if(C6_BOARD STREQUAL "corep4x")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE C6_BOARD_COREP4X=1)
endif()
