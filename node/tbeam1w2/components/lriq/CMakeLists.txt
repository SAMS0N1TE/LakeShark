# LR2021 I/Q library and ESP adapter, vendored from lr2021-sdr (MIT, see LICENSE).
idf_component_register(SRCS "lr2021_iq.c" "lr2021_iq_dev.c" "lr2021_iq_tx.c" "radio.c" "board.c" "board_profile.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_spi esp_driver_gpio esp_driver_i2c esp_timer nvs_flash)
# The T-Beam front end reaches 30 MHz..3.9 GHz; keep the wide tuning range.
target_compile_definitions(${COMPONENT_LIB} PRIVATE LR2021_IQ_MIN_HZ=30000000u LR2021_IQ_MAX_HZ=3900000000u)
