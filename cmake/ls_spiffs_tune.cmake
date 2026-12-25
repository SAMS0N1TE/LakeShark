# App storage: two of our own files inside the SDK's SPIFFS, which has no
# setting for either. ls_spiffs_gc.c picks the block to clean; ls_spiffs_io.c
# reads through the mapped flash and writes whole pages. The SDK's files stay
# as they are: only the ones that call these are told our names.
idf_component_get_property(ls_spiffs_lib spiffs COMPONENT_LIB)
idf_component_get_property(ls_spiffs_dir spiffs COMPONENT_DIR)
target_sources(${ls_spiffs_lib} PRIVATE
    "${CMAKE_SOURCE_DIR}/cmake/ls_spiffs_gc.c"
    "${CMAKE_SOURCE_DIR}/cmake/ls_spiffs_io.c")
set_property(SOURCE
    "${ls_spiffs_dir}/spiffs/src/spiffs_nucleus.c"
    "${ls_spiffs_dir}/spiffs/src/spiffs_hydrogen.c"
    TARGET_DIRECTORY ${ls_spiffs_lib} APPEND PROPERTY COMPILE_DEFINITIONS
    "spiffs_gc_check=ls_spiffs_gc_check")
set_property(SOURCE "${ls_spiffs_dir}/esp_spiffs.c"
    TARGET_DIRECTORY ${ls_spiffs_lib} APPEND PROPERTY COMPILE_DEFINITIONS
    "spiffs_api_read=ls_spiffs_read" "spiffs_api_write=ls_spiffs_write")
