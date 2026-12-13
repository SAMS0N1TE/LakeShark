cmake_minimum_required(VERSION 3.18)
set(PROJECT_VER "0.17.1")
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components/pmtiles")
# LakeShark Node for the LilyGO T-Beam 1W2 (ESP32-S3 + LR2021): a radio the
# LakeShark P4 drives over BLE. See PROTOCOL.md.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(lakeshark_node_tbeam1w2)
# exFAT cards (the 64 GB card): IDF 5.5 ships exFAT off; this turns it on.
include("${CMAKE_CURRENT_LIST_DIR}/fatfs-exfat.cmake")

# TinyUF2's layout (partitions.csv, UF2.md). IDF flashes the app to the
# "default boot partition", which is the factory one when there is one: here
# that is TinyUF2's own drive app at 0x810000. The node's app goes to ota_0,
# and otadata is written to boot ota_0 (otadata_ota0.bin, made below), so an
# old TinyUF2 left in its slot never starts in place of the node.
foreach(t flash app-flash otadata-flash)
    if(TARGET ${t})
        foreach(p FLASH_FILE FLASH_ENTRY IMAGES)
            get_property(v TARGET ${t} PROPERTY ${p})
            string(REPLACE "0x810000" "0x10000" v "${v}")
            string(REPLACE "ota_data_initial.bin" "otadata_ota0.bin" v "${v}")
            set_property(TARGET ${t} PROPERTY ${p} "${v}")
        endforeach()
    endif()
endforeach()

# Release images next to the app .bin: the .uf2 for a TinyUF2 drive (checked
# back against the .bin), a full image from 0x0, and otadata_ota0.bin.
idf_build_get_property(build_dir BUILD_DIR)
idf_build_get_property(python PYTHON)
set(node_uf2 "${build_dir}/lakeshark-node-tbeam1w2-${PROJECT_VER}.uf2")
add_custom_command(OUTPUT "${node_uf2}" "${build_dir}/otadata_ota0.bin"
    COMMAND ${python} "${CMAKE_CURRENT_LIST_DIR}/uf2/node_images.py" build --build-dir "${build_dir}" --version ${PROJECT_VER}
    DEPENDS gen_project_binary "${build_dir}/.bin_timestamp" partition_table_bin
            "${CMAKE_CURRENT_LIST_DIR}/uf2/node_images.py" "${CMAKE_CURRENT_LIST_DIR}/uf2/uf2conv.py"
    VERBATIM)
add_custom_target(node_images ALL DEPENDS "${node_uf2}")
foreach(t flash otadata-flash)
    if(TARGET ${t})
        add_dependencies(${t} node_images)
    endif()
endforeach()
