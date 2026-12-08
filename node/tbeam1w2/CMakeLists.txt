cmake_minimum_required(VERSION 3.18)
set(PROJECT_VER "0.1.0")
# LakeShark Node for the LilyGO T-Beam 1W2 (ESP32-S3 + LR2021): a radio the
# LakeShark P4 drives over BLE. See PROTOCOL.md.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(lakeshark_node_tbeam1w2)
