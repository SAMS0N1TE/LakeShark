# Writes ls_build_key.h (cmake -P, on every build; the file changes only when the key does).
#   -DOUT=<header path>
# The key is read from the file named by LAKESHARK_BUILD_KEY_FILE, else ~/.lakeshark/build_key.txt:
#   kid=k1
#   key=<64 hex digits>
# That file is a private build input and never part of this repository. Without it the build is a
# community build (LS_BUILD_KEY_PRESENT 0). LAKESHARK_COMMUNITY_BUILD=1 forces a community build.
# A key file that is there but malformed stops the build: a release must never drop to community
# silently.
if(NOT OUT)
    message(FATAL_ERROR "ls_official_key.cmake: OUT not set")
endif()

set(kfile "$ENV{LAKESHARK_BUILD_KEY_FILE}")
if(NOT kfile)
    if(DEFINED ENV{USERPROFILE} AND EXISTS "$ENV{USERPROFILE}/.lakeshark/build_key.txt")
        set(kfile "$ENV{USERPROFILE}/.lakeshark/build_key.txt")
    elseif(DEFINED ENV{HOME} AND EXISTS "$ENV{HOME}/.lakeshark/build_key.txt")
        set(kfile "$ENV{HOME}/.lakeshark/build_key.txt")
    endif()
elseif(NOT EXISTS "${kfile}")
    message(FATAL_ERROR "LAKESHARK_BUILD_KEY_FILE names a file that is not there")
endif()
if("$ENV{LAKESHARK_COMMUNITY_BUILD}" STREQUAL "1")
    set(kfile "")
endif()

set(body "/* Made by main/ls_official_key.cmake. Never commit. */\n#pragma once\n#include <stdint.h>\n")
if(kfile)
    file(STRINGS "${kfile}" lines)
    set(kid "")
    set(key "")
    foreach(l IN LISTS lines)
        if(l MATCHES "^[ \t]*kid[ \t]*=[ \t]*([a-z0-9]+)[ \t]*$")
            set(kid "${CMAKE_MATCH_1}")
        elseif(l MATCHES "^[ \t]*key[ \t]*=[ \t]*([0-9a-fA-F]+)[ \t]*$")
            set(key "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    string(LENGTH "${kid}" kl)
    string(LENGTH "${key}" kn)
    if(kl LESS 1 OR kl GREATER 8 OR NOT kn EQUAL 64)
        message(FATAL_ERROR "build key file: need kid=<1-8 of a-z0-9> and key=<64 hex>")
    endif()
    string(TOLOWER "${key}" key)
    string(SHA256 mask "lakeshark-build-mask:${key}")
    set(xs "")
    set(ms "")
    foreach(i RANGE 0 31)
        math(EXPR o "${i} * 2")
        string(SUBSTRING "${key}" ${o} 2 kb)
        string(SUBSTRING "${mask}" ${o} 2 mb)
        math(EXPR x "0x${kb} ^ 0x${mb}" OUTPUT_FORMAT HEXADECIMAL)
        string(APPEND xs "${x},")
        string(APPEND ms "0x${mb},")
    endforeach()
    string(APPEND body "#define LS_BUILD_KEY_PRESENT 1\n#define LS_BUILD_KID \"${kid}\"\n"
        "static const uint8_t s_t0[32] = {${xs}};\nstatic const uint8_t s_t1[32] = {${ms}};\n")
else()
    string(APPEND body "#define LS_BUILD_KEY_PRESENT 0\n")
endif()

set(old "")
if(EXISTS "${OUT}")
    file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL body)
    file(WRITE "${OUT}" "${body}")
endif()
