
set(srcs
    "audio_player.cpp"
)

set(includes
    "include"
)

set(requires "")

# LakeShark distributes the WAV player without the Helix decoder.

if(CONFIG_AUDIO_PLAYER_ENABLE_WAV OR CONFIG_AUDIO_PLAYER_ENABLE_STREAMING)
    list(APPEND srcs "audio_wav.cpp")
endif()
if(CONFIG_AUDIO_PLAYER_ENABLE_STREAMING)
    list(APPEND srcs "codecs/ls_decode.c" "${CMAKE_CURRENT_LIST_DIR}/codecs/ls_decode_codecs.c")
endif()
# MP3, FLAC and Ogg (codecs/ls_decode_codecs.c) are MUSIC's: where MUSIC is a
# firmware module (CONFIG_LS_APP_MODULES) they are built into it instead.
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ls_modules.cmake)
ls_modules_filter(srcs "components/chmorgan__esp-audio-player/")

idf_component_register(SRCS "${srcs}"
                       REQUIRES "${requires}"
                       INCLUDE_DIRS "${includes}"
                       REQUIRES driver
)
