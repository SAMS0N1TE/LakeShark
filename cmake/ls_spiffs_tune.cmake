# The SDK's header has no way to set the weight, so ours goes in front of it.
idf_component_get_property(ls_spiffs_lib spiffs COMPONENT_LIB)
target_compile_options(${ls_spiffs_lib} PRIVATE
    "$<$<COMPILE_LANGUAGE:C>:-include${CMAKE_SOURCE_DIR}/components/lakeshark/board/ls_spiffs_tune.h>")
