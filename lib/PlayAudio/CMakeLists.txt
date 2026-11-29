if (NOT TARGET PlayAudio)
    add_library(PlayAudio INTERFACE)

    target_sources(PlayAudio INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/i2s_audio_init.cpp
        ${CMAKE_CURRENT_LIST_DIR}/audio_codec.cpp
        ${CMAKE_CURRENT_LIST_DIR}/ReadBuffer.cpp
        ${CMAKE_CURRENT_LIST_DIR}/PlayAudio.cpp
        ${CMAKE_CURRENT_LIST_DIR}/PlayNone.cpp
        ${CMAKE_CURRENT_LIST_DIR}/PlayWav.cpp
        ${CMAKE_CURRENT_LIST_DIR}/WavParser.cpp
        ${CMAKE_CURRENT_LIST_DIR}/WavDecoder.cpp
    )

    target_link_libraries(PlayAudio INTERFACE
        hardware_flash
        hardware_irq
        pico_stdlib
        pico_multicore
        pico_fatfs
        fatfs_owner
        pico_audio_32b
        pico_audio_i2s_32b
    )
    target_include_directories(PlayAudio INTERFACE ${CMAKE_CURRENT_LIST_DIR})
endif()