set(LS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(LR433 "${LS_ROOT}/components/apps/tui/experiments")
set(LS_REC "${LS_ROOT}/components/lakeshark/apps/rec")
set(LS_SUB "${LS_ROOT}/components/lakeshark/apps/subghz")
set(LS_RADIO "${LS_ROOT}/components/lakeshark/radio")
set(NODE_APPS "${CMAKE_CURRENT_LIST_DIR}/../sdk/apps")
idf_component_register(SRCS "node_main.c" "node_link.c" "node_oled.c" "node_ui.c" "node_ui_draw.c" "node_ui_apps.c" "node_ui_dr.c" "node_cfg.c" "mesh_line.c" "mesh_tx.c" "node_keys.c" "node_radio.c" "node_scan.c" "node_gps.c" "census_dsp.c" "node_sd.c" "node_apps.c" "node_pad.c" "node_hid.c" "node_padrf.c" "node_padwifi.c" "node_hw.c" "node_mesh.c" "node_lrrssi.c" "node_drones.c" "node_napp.c" "node_napp_syms.c" "node_napp_hw.c" "node_pins.c" "pins_core.c" "node_uf2.c"
    "${LR433}/lr433_dec.c" "${LS_REC}/rec_ism.c" "${LS_REC}/rec_fsk.c"
    "${LS_SUB}/subghz_pwm.c" "${LS_SUB}/subghz_file.c" "${LS_RADIO}/ls_sub_fsk.c"
    "subghz_core.c" "node_subghz.c"
    "node_receive.c" "meter_iq.c" "node_ui_receive.c" "${LR433}/../ls_meters.c"
    "node_classify.c" "watch_core.c" "node_watch.c" "node_ui_watch.c"
    "node_map.c" "node_ui_map.c" "node_map_tiles.c" "node_map_mvt.c" "node_sound.c" "node_sound_probe.c"
    "${NODE_APPS}/pocsag/pg_dec.c" "${NODE_APPS}/pocsag/pg_lr.c" "${NODE_APPS}/sensors/s4_lr.c"
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "${LR433}" "${LS_REC}" "${LS_SUB}" "${LS_RADIO}"
        "${NODE_APPS}/pocsag" "${NODE_APPS}/sensors" "${NODE_APPS}/../include"
        "${LS_ROOT}/components/lakeshark/core" "${LS_ROOT}/components/ls_textpack/include"
    REQUIRES lriq rid elf_loader pmtiles mbedtls fatfs sdmmc esp_driver_sdspi bt esp_ringbuf esp_coex esp_wifi esp_netif esp_event esp_adc esp_timer esp_driver_gpio esp_driver_i2c
             esp_driver_uart esp_driver_usb_serial_jtag nvs_flash
             esp_driver_ledc esp_driver_pcnt app_update spi_flash esp_partition)
# rec_ism also contains the P4 timeline publisher, which the node drops at link time.
set_source_files_properties("${LS_REC}/rec_ism.c" PROPERTIES COMPILE_OPTIONS "-Wno-format-truncation")
set_source_files_properties("${NODE_APPS}/sensors/s4_lr.c" PROPERTIES COMPILE_DEFINITIONS NODE_BUILTIN)
