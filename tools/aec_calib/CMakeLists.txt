# Build libaec_calib.so (AEC echo-path calibration tool) for Android ARMv7.
# Reuses the engine's OpenSL ES audio backend (audio_io_opensl) so the test
# burst is played through the exact same playback path as TTS.
cmake_minimum_required(VERSION 3.16)
project(aec_calib CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_library(OPENSL_LIB OpenSLES REQUIRED)
find_library(LOG_LIB log REQUIRED)

add_library(aec_calib SHARED
    ${XZ_SRC_DIR}/audio_io.cc
    ${XZ_SRC_DIR}/audio_io_opensl.cc
    ${XZ_SRC_DIR}/resampler.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/aec_calib.cc
)

target_compile_definitions(aec_calib PRIVATE XZ_USE_OPENSL_BACKEND)

target_include_directories(aec_calib PRIVATE ${XZ_SRC_DIR})

target_link_libraries(aec_calib PRIVATE ${OPENSL_LIB} ${LOG_LIB} dl m c++_shared)
