# CMake for building libxiaozhi.so (Android JNI) with the OpenSL ES audio
# backend. This is invoked from scripts/build_apk.sh with the NDK toolchain.
cmake_minimum_required(VERSION 3.16)
project(xiaozhi_android_lib C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_C_STANDARD 11)

# Web log viewer (/log + /api/log + rolling log buffer). Off by default.
option(XZ_ENABLE_LOG_PAGE "Build the /log web log viewer" OFF)

find_library(OPENSL_LIB OpenSLES REQUIRED)
find_library(LOG_LIB log REQUIRED)

# MNN KWS + MNN Silero VAD (shared setup with the CLI). The APK always has the
# KWS, so fetch kaldi-native-fbank too.
set(XZ_MNN_WITH_FBANK ON)
include(${XZ_SRC_DIR}/../cmake/mnn_deps.cmake)

set(SOURCES
    ${XZ_SRC_DIR}/main.cc
    ${XZ_SRC_DIR}/app.cc
    ${XZ_SRC_DIR}/state_machine.cc
    ${XZ_SRC_DIR}/config.cc
    ${XZ_SRC_DIR}/config_server.cc
    ${XZ_SRC_DIR}/http_server.cc
    ${XZ_SRC_DIR}/system_info.cc
    ${XZ_SRC_DIR}/websocket.cc
    ${XZ_SRC_DIR}/protocol.cc
    ${XZ_SRC_DIR}/log.cc
    ${XZ_SRC_DIR}/opus_codec.cc
    ${XZ_SRC_DIR}/aec.cc
    ${XZ_SRC_DIR}/aec_calib.cc
    ${XZ_SRC_DIR}/resampler.cc
    ${XZ_SRC_DIR}/vad.cc
    ${XZ_SRC_DIR}/vad_mnn/silero_vad_mnn.cc
    ${XZ_SRC_DIR}/prompt.cc
    ${XZ_SRC_DIR}/timer.cc
    ${XZ_SRC_DIR}/key_monitor.cc
    ${XZ_SRC_DIR}/audio_io.cc
    ${XZ_SRC_DIR}/audio_io_opensl.cc
    ${XZ_SRC_DIR}/uni4mic_capture.cc
    ${XZ_SRC_DIR}/mcp/mcp_server.cc
    ${XZ_SRC_DIR}/mcp/http_stream.cc
    ${XZ_SRC_DIR}/mcp/media_player_impl.cc
    ${XZ_SRC_DIR}/mcp/bluetooth.cc
    ${XZ_SRC_DIR}/mcp/bluetooth_stub.cc
    ${XZ_SRC_DIR}/mcp/bluetooth_jni.cc
    ${XZ_SRC_DIR}/wifi.cc
    ${XZ_SRC_DIR}/wifi_stub.cc
    ${XZ_SRC_DIR}/wifi_jni.cc
    ${XZ_SRC_DIR}/volume.cc
    ${XZ_SRC_DIR}/volume_stub.cc
    ${XZ_SRC_DIR}/volume_jni.cc
    ${XZ_SRC_DIR}/mcp/led.cc
    ${XZ_SRC_DIR}/mcp/tools/bluetooth_tool.cc
    ${XZ_SRC_DIR}/mcp/tools/music_tool.cc
    ${XZ_SRC_DIR}/mcp/tools/volume_tool.cc
    ${XZ_SRC_DIR}/mcp/tools/aec_tool.cc
    ${XZ_SRC_DIR}/mcp/tools/led_tool.cc
    ${XZ_SRC_DIR}/mcp/tools/device_tool.cc
    ${XZ_SRC_DIR}/mcp/tools/session_tool.cc
    ${XZ_SRC_DIR}/mcp/tools/wifi_tool.cc
    ${XZ_SRC_DIR}/mcp/tools/timer_tool.cc
    ${XZ_SRC_DIR}/wake_word_mnn.cc
    ${XZ_SRC_DIR}/kws_mnn/feature_extractor.cc
    ${XZ_SRC_DIR}/kws_mnn/symbol_table.cc
    ${XZ_SRC_DIR}/kws_mnn/context_graph.cc
    ${XZ_SRC_DIR}/kws_mnn/mnn_models.cc
    ${XZ_SRC_DIR}/kws_mnn/keyword_decoder.cc
    ${XZ_SRC_DIR}/kws_mnn/kws.cc
    ${XZ_SRC_DIR}/xz_jni.cc
    ${XZ_SRC_DIR}/../third_party/cJSON/cJSON.c
)

add_library(xiaozhi SHARED ${SOURCES})

if(XZ_ENABLE_LOG_PAGE)
    target_sources(xiaozhi PRIVATE ${XZ_SRC_DIR}/log_store.cc)
endif()

target_include_directories(xiaozhi PRIVATE
    ${XZ_SRC_DIR}
    ${XZ_THIRD_PARTY_DIR}
    ${XZ_THIRD_PARTY_DIR}/cJSON
    ${XZ_OPUS_INCLUDE}
    ${XZ_WEBRTC_APM_INCLUDE}
    ${kaldi_native_fbank_SOURCE_DIR}
)

# OpenSL ES audio backend: the normal Android audio path (HAL routes to the
# mic/speaker), so the app needs no root / /dev/snd access. The MNN KWS and MNN
# Silero VAD are always compiled into the Android lib.
target_compile_definitions(xiaozhi PRIVATE
    XZ_USE_OPENSL_BACKEND
    XZ_USE_JNI_BLUETOOTH
    XZ_USE_JNI_WIFI
    XZ_USE_JNI_VOLUME
    XZ_USE_MNN_VAD=1
    XZ_ENABLE_LOG_PAGE=$<BOOL:${XZ_ENABLE_LOG_PAGE}>
)

target_link_libraries(xiaozhi PRIVATE ${OPENSL_LIB})

# OpenSSL 3.x (static, built by scripts/build_android.sh for ARMv7).
target_include_directories(xiaozhi PRIVATE ${XZ_OPENSSL_INCLUDE})
target_link_libraries(xiaozhi PRIVATE
    ${XZ_OPENSSL_SSL_LIB}
    ${XZ_OPENSSL_CRYPTO_LIB}
)

# minimp3 (MP3 decode, single header in third_party/minimp3).
if(XZ_MINIMP3_INCLUDE)
    target_include_directories(xiaozhi PRIVATE ${XZ_MINIMP3_INCLUDE})
endif()

target_link_libraries(xiaozhi PRIVATE
    ${LOG_LIB}
    ${XZ_OPUS_LIB}
    ${XZ_WEBRTC_APM_LIB}
    mnn_deps
    kaldi-native-fbank-core
    dl
    m
    c++_shared
)

# webrtc-audio-processing needs abseil headers (installed into same prefix).
if(XZ_WEBRTC_APM_ABSL_INCLUDE)
    target_include_directories(xiaozhi PRIVATE ${XZ_WEBRTC_APM_ABSL_INCLUDE})
endif()
