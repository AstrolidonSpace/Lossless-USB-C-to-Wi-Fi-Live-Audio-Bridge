cmake_minimum_required(VERSION 3.16)
project(wifi_audio_receiver CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(wifi_audio_receiver
    src/main.cpp
)

target_include_directories(wifi_audio_receiver PRIVATE src)

if(WIN32)
    target_link_libraries(wifi_audio_receiver PRIVATE
        ws2_32
        ole32
        avrt
        winmm
    )
    target_compile_definitions(wifi_audio_receiver PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(wifi_audio_receiver PRIVATE Threads::Threads)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(PORTAUDIO QUIET portaudio-2.0)
        if(PORTAUDIO_FOUND)
            target_include_directories(wifi_audio_receiver PRIVATE ${PORTAUDIO_INCLUDE_DIRS})
            target_link_libraries(wifi_audio_receiver PRIVATE ${PORTAUDIO_LIBRARIES})
            target_compile_definitions(wifi_audio_receiver PRIVATE HAVE_PORTAUDIO=1)
        endif()
    endif()
endif()
