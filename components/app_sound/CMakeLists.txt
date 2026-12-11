# The touchdown clip (16 kHz mono s16le). assets/touchdown.pcm is the
# generated default (tools/gen_sound.py). A local assets/touchdown_custom.pcm,
# made with `tools/gen_sound.py --clip FILE`, takes its place when present; it
# is git-ignored so third-party audio stays out of the repository.
# Public releases (Idea center) build with -DTD_PUBLIC_RELEASE=ON, which always
# uses the bundled clip.
set(td_clip "${CMAKE_CURRENT_LIST_DIR}/assets/touchdown.pcm")
if(NOT TD_PUBLIC_RELEASE AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/assets/touchdown_custom.pcm")
    set(td_clip "${CMAKE_CURRENT_LIST_DIR}/assets/touchdown_custom.pcm")
endif()
set(td_embed "${CMAKE_CURRENT_BINARY_DIR}/clip/touchdown.pcm")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # Same embedded name either way: symbols _binary_touchdown_pcm_*.
    configure_file("${td_clip}" "${td_embed}" COPYONLY)
    message(STATUS "Touchdown clip: ${td_clip}")
endif()

idf_component_register(SRCS "app_sound.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES esp-mosaico-bsp espressif__esp_codec_dev esp_driver_i2s log
    EMBED_FILES "${td_embed}")
