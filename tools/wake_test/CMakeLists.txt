# Build libwake_test.so (wake-word test tool) for Android ARMv7.
# Reuses the engine's OpenSL ES audio backend + sherpa-onnx KWS/VAD so the test
# exercises the exact same mic capture and detection path as the app.
cmake_minimum_required(VERSION 3.16)
project(wake_test CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_library(OPENSL_LIB OpenSLES REQUIRED)
find_library(LOG_LIB log REQUIRED)

add_library(wake_test SHARED
    ${XZ_SRC_DIR}/audio_io.cc
    ${XZ_SRC_DIR}/audio_io_opensl.cc
    ${XZ_SRC_DIR}/resampler.cc
    ${XZ_SRC_DIR}/log.cc
    ${XZ_SRC_DIR}/vad.cc
    ${XZ_SRC_DIR}/wake_word_sherpa.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/wake_test.cc
)

target_compile_definitions(wake_test PRIVATE
    XZ_USE_OPENSL_BACKEND
    XZ_BUILD_WAKE_WORD=1
)

target_include_directories(wake_test PRIVATE
    ${XZ_SRC_DIR}
    ${XZ_THIRD_PARTY_DIR}
    ${XZ_SHERPA_INCLUDE}
)

target_link_libraries(wake_test PRIVATE
    ${OPENSL_LIB}
    ${LOG_LIB}
    ${XZ_SHERPA_LIB}
    dl
    m
    c++_shared
)
