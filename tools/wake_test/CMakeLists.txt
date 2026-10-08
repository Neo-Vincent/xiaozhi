# Build libwake_test.so (wake-word test tool) for Android ARMv7.
# Reuses the engine's OpenSL ES audio backend + MNN KWS/VAD so the test
# exercises the exact same mic capture and detection path as the app.
cmake_minimum_required(VERSION 3.16)
project(wake_test CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_library(OPENSL_LIB OpenSLES REQUIRED)
find_library(LOG_LIB log REQUIRED)

# MNN KWS + MNN Silero VAD (shared setup with the CLI / APK).
set(XZ_MNN_WITH_FBANK ON)
include(${XZ_SRC_DIR}/../cmake/mnn_deps.cmake)

add_library(wake_test SHARED
    ${XZ_SRC_DIR}/audio_io.cc
    ${XZ_SRC_DIR}/audio_io_opensl.cc
    ${XZ_SRC_DIR}/resampler.cc
    ${XZ_SRC_DIR}/log.cc
    ${XZ_SRC_DIR}/vad.cc
    ${XZ_SRC_DIR}/vad_mnn/silero_vad_mnn.cc
    ${XZ_SRC_DIR}/wake_word_mnn.cc
    ${XZ_SRC_DIR}/kws_mnn/feature_extractor.cc
    ${XZ_SRC_DIR}/kws_mnn/symbol_table.cc
    ${XZ_SRC_DIR}/kws_mnn/context_graph.cc
    ${XZ_SRC_DIR}/kws_mnn/mnn_models.cc
    ${XZ_SRC_DIR}/kws_mnn/keyword_decoder.cc
    ${XZ_SRC_DIR}/kws_mnn/kws.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/wake_test.cc
)

target_compile_definitions(wake_test PRIVATE
    XZ_USE_OPENSL_BACKEND
    XZ_USE_MNN_VAD=1
)

target_include_directories(wake_test PRIVATE
    ${XZ_SRC_DIR}
    ${XZ_THIRD_PARTY_DIR}
    ${kaldi_native_fbank_SOURCE_DIR}
)

target_link_libraries(wake_test PRIVATE
    ${OPENSL_LIB}
    ${LOG_LIB}
    mnn_deps
    kaldi-native-fbank-core
    dl
    m
    c++_shared
)
