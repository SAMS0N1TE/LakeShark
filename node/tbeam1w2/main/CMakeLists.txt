idf_component_register(SRCS "node_main.c" "node_link.c" "node_oled.c" "node_radio.c" "node_scan.c" "node_gps.c"
    INCLUDE_DIRS "."
    REQUIRES lriq bt esp_ringbuf esp_coex esp_wifi esp_netif esp_event esp_adc esp_timer esp_driver_gpio esp_driver_i2c
             esp_driver_uart esp_driver_usb_serial_jtag nvs_flash)
