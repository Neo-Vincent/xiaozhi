cmake_minimum_required(VERSION 3.16)
project(xiaozhi_cli C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# sherpa-onnx provides the neural Silero VAD (and a fallback KWS when
# XZ_USE_MNN_KWS=OFF). MNN provides the default wake-word keyword spotter.
option(XZ_BUILD_WAKE_WORD "Build with sherpa-onnx (Silero VAD / fallback KWS)" ON)
# Audio backend: OpenSL ES on Android (the normal app audio path via the system
# HAL, no root). Host/Linux builds get a null backend (headless protocol/MCP
# debugging) because OpenSL ES is Android-only.
#
# XZ_USE_RESPEAKER_BACKEND selects the Seeed ReSpeaker Core v2 backend, which
# uses the board's librespeaker SDK (PulseCollector -> VEP AEC/beamforming ->
# beam selector) for the capture front-end and ALSA/PulseAudio for playback.
# That port does its AEC on-device, so it is built with XZ_USE_WEBRTC_APM=OFF
# (a stub Aec is linked in) and XZ_BUILD_WAKE_WORD=OFF (VAD-trigger wake).
option(XZ_USE_RESPEAKER_BACKEND "Use the ReSpeaker Core v2 (librespeaker) audio backend" OFF)
option(XZ_USE_WEBRTC_APM "Build with WebRTC AudioProcessing (AEC3/NS)" ON)
# Wake-word backend: the MNN keyword spotter (kws_mnn port) replaces the
# sherpa-onnx ONNX KWS. The neural Silero VAD still comes from sherpa-onnx, so
# XZ_BUILD_WAKE_WORD still controls the VAD dependency.
option(XZ_USE_MNN_KWS "Use the MNN keyword spotter for wake-word detection" ON)


# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------

# libopus
find_path(OPUS_INCLUDE_DIR opus/opus.h
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/local-prefix/include)
if(NOT OPUS_INCLUDE_DIR)
    find_path(OPUS_INCLUDE_DIR opus.h
        PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/local-prefix/include)
endif()
find_library(OPUS_LIBRARY opus
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/local-prefix/lib)
if(NOT OPUS_INCLUDE_DIR OR NOT OPUS_LIBRARY)
    message(FATAL_ERROR "libopus not found; run scripts/fetch_linux_deps.sh")
endif()

# minimp3 (MP3 decode) - single-header, no build dependency.
find_path(MINIMP3_INCLUDE_DIR minimp3.h
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/minimp3)
if(NOT MINIMP3_INCLUDE_DIR)
    message(FATAL_ERROR "minimp3.h not found; copy third_party/minimp3/minimp3.h")
endif()

# webrtc-audio-processing (AEC3)
if(XZ_USE_WEBRTC_APM)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND AND NOT WEBRTC_APM_LIBRARY)
        pkg_check_modules(WEBRTC_APM QUIET IMPORTED_TARGET webrtc-audio-processing-1)
        if(WEBRTC_APM_FOUND)
            set(WEBRTC_APM_USE_PKGCONFIG ON)
        endif()
    endif()
    if(NOT WEBRTC_APM_USE_PKGCONFIG AND NOT WEBRTC_APM_LIBRARY)
        find_path(WEBRTC_APM_INCLUDE_DIR
            webrtc/modules/audio_processing/include/audio_processing.h
            PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/webrtc-apm-prefix/include/webrtc-audio-processing-1)
        find_library(WEBRTC_APM_LIBRARY NAMES webrtc-audio-processing-1 webrtc-audio-processing
            PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/webrtc-apm-prefix/lib/x86_64-linux-gnu
                  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/webrtc-apm-prefix/lib)
        if(NOT WEBRTC_APM_INCLUDE_DIR OR NOT WEBRTC_APM_LIBRARY)
            message(FATAL_ERROR "webrtc-audio-processing not found; run scripts/build_webrtc_apm.sh")
        endif()
    endif()
endif()

# ReSpeaker Core v2 SDK (librespeaker) + ALSA, only for the ReSpeaker backend.
if(XZ_USE_RESPEAKER_BACKEND)
    find_path(RESPEAKER_INCLUDE_DIR respeaker.h
        HINTS ENV RESPEAKER_INCLUDE_DIR
        PATHS /usr/include/respeaker
              /usr/local/include/respeaker
              ${CMAKE_CURRENT_SOURCE_DIR}/third_party/respeaker/include/respeaker)
    find_library(RESPEAKER_LIBRARY NAMES respeaker
        HINTS ENV RESPEAKER_LIBRARY_DIR
        PATHS /usr/lib/arm-linux-gnueabihf /usr/local/lib)
    find_library(SNOWBOY_LIBRARY NAMES snowboy
        PATHS /usr/lib/arm-linux-gnueabihf /usr/local/lib)
    find_library(ASOUND_LIBRARY NAMES asound)
    if(NOT RESPEAKER_INCLUDE_DIR OR NOT RESPEAKER_LIBRARY OR NOT ASOUND_LIBRARY)
        message(FATAL_ERROR
            "librespeaker/ALSA not found. Install librespeaker-dev or pass "
            "-DRESPEAKER_INCLUDE_DIR=... -DRESPEAKER_LIBRARY=...")
    endif()
endif()

if(XZ_BUILD_WAKE_WORD)
    find_path(SHERPA_INCLUDE_DIR c-api/c-api.h
        PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/sherpa-onnx)
    find_library(SHERPA_LIBRARY NAMES sherpa-onnx-c-api sherpa-onnx
        PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/sherpa-prefix/lib
              ${CMAKE_CURRENT_SOURCE_DIR}/third_party/sherpa-android/armeabi-v7a)
    if(NOT SHERPA_INCLUDE_DIR OR NOT SHERPA_LIBRARY)
        message(WARNING "sherpa-onnx not found; building without wake word")
        set(XZ_BUILD_WAKE_WORD OFF)
    endif()
endif()

# ---------------------------------------------------------------------------
# MNN keyword spotter (wake-word KWS).
#
# Ported from kws_mnn (sherpa-onnx logic, Apache-2.0): MNN runs the
# encoder/decoder/joiner, and feature extraction + streaming decode + pinyin
# keyword matching live in src/kws_mnn. MNN and kaldi-native-fbank are fetched
# and built statically (set FETCHCONTENT_SOURCE_DIR_MNN /
# FETCHCONTENT_SOURCE_DIR_KALDI_NATIVE_FBANK to reuse existing checkouts).
# ---------------------------------------------------------------------------
if(XZ_USE_MNN_KWS)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "static deps for MNN" FORCE)

    set(MNN_BUILD_SHARED_LIBS OFF CACHE BOOL "MNN static lib" FORCE)
    set(MNN_SEP_BUILD OFF CACHE BOOL "must be OFF for static build" FORCE)
    set(MNN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_CONVERTER OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_DEMO OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_QUANTOOLS OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_TRAIN OFF CACHE BOOL "" FORCE)
    set(MNN_EVALUATION OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_OPENCV OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_TEST OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_PROTOBUFFER OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_LLM OFF CACHE BOOL "" FORCE)

    # Target the arm32 NEON kernels / avoid ARMv8.2 FP16 on 32-bit ARM (the
    # ReSpeaker / R1). MNN's CMake otherwise builds x86 SSE kernels if the
    # cross build's processor is not detected as arm.
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
        set(MNN_USE_SSE OFF CACHE BOOL "" FORCE)
        set(MNN_ARM82 OFF CACHE BOOL "" FORCE)
        set(MNN_SUPPORT_FP16_ARMV7 OFF CACHE BOOL "" FORCE)
    endif()

    include(FetchContent)
    FetchContent_Declare(MNN
        URL https://github.com/alibaba/MNN/archive/refs/tags/3.6.1.tar.gz
        URL_HASH SHA256=4b6065c4e2674318f5bf1dc75836ce4d30c17bfe598c4a1b11b7d0b2092b06e6
        DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(MNN)

    # MNN does not export its include dirs as a target property; wrap them.
    add_library(kws_mnn_mnn INTERFACE)
    target_link_libraries(kws_mnn_mnn INTERFACE MNN)
    target_include_directories(kws_mnn_mnn INTERFACE
        ${MNN_SOURCE_DIR}/include
        ${MNN_SOURCE_DIR}/source
        ${MNN_SOURCE_DIR}/express
        ${MNN_SOURCE_DIR}/tools
        ${MNN_SOURCE_DIR}/codegen)

    set(KALDI_NATIVE_FBANK_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(KALDI_NATIVE_FBANK_BUILD_PYTHON OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(kaldi_native_fbank
        GIT_REPOSITORY https://github.com/csukuangfj/kaldi-native-fbank.git
        GIT_TAG v1.22.3)
    FetchContent_MakeAvailable(kaldi_native_fbank)
endif()

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
set(XZ_SOURCES
    src/main.cc
    src/app.cc
    src/state_machine.cc
    src/config.cc
    src/config_server.cc
    src/http_server.cc
    src/system_info.cc
    src/websocket.cc
    src/protocol.cc
    src/log.cc
    src/log_store.cc
    src/opus_codec.cc
    src/aec_calib.cc
    src/resampler.cc
    src/vad.cc
    src/prompt.cc
    src/key_monitor.cc
    src/audio_io.cc
    src/mcp/mcp_server.cc
    src/mcp/http_stream.cc
    src/mcp/media_player_impl.cc
    src/mcp/bluetooth.cc
    src/mcp/bluetooth_stub.cc
    src/wifi.cc
    src/wifi_stub.cc
    src/volume.cc
    src/volume_stub.cc
    src/mcp/led.cc
    src/mcp/tools/bluetooth_tool.cc
    src/mcp/tools/music_tool.cc
    src/mcp/tools/volume_tool.cc
    src/mcp/tools/aec_tool.cc
    src/mcp/tools/led_tool.cc
    third_party/cJSON/cJSON.c
)

if(ANDROID)
    list(APPEND XZ_SOURCES src/audio_io_opensl.cc)
endif()

if(XZ_USE_RESPEAKER_BACKEND)
    list(APPEND XZ_SOURCES src/audio_io_respeaker.cc src/respeaker_rt_shim.cc)
endif()

if(XZ_USE_WEBRTC_APM)
    list(APPEND XZ_SOURCES src/aec.cc)
else()
    list(APPEND XZ_SOURCES src/aec_stub.cc)
endif()

# MNN keyword-spotter sources (shared by the main binary and the helper).
set(KWS_MNN_SOURCES
    src/kws_mnn/feature_extractor.cc
    src/kws_mnn/symbol_table.cc
    src/kws_mnn/context_graph.cc
    src/kws_mnn/mnn_models.cc
    src/kws_mnn/keyword_decoder.cc
    src/kws_mnn/kws.cc)

if(XZ_USE_MNN_KWS)
    list(APPEND XZ_SOURCES ${KWS_MNN_SOURCES} src/wake_word_mnn.cc)
elseif(XZ_BUILD_WAKE_WORD)
    list(APPEND XZ_SOURCES src/wake_word_sherpa.cc)
else()
    list(APPEND XZ_SOURCES src/wake_word_stub.cc)
endif()

add_executable(xiaozhi_cli ${XZ_SOURCES})

# Android: OpenSL ES audio backend.
if(ANDROID)
    target_compile_definitions(xiaozhi_cli PRIVATE XZ_USE_OPENSL_BACKEND)
endif()

if(XZ_USE_RESPEAKER_BACKEND)
    target_compile_definitions(xiaozhi_cli PRIVATE XZ_USE_RESPEAKER_BACKEND)
endif()

# Let src/vad.cc know whether sherpa-onnx (neural VAD) is compiled in.
target_compile_definitions(xiaozhi_cli PRIVATE
    XZ_BUILD_WAKE_WORD=$<BOOL:${XZ_BUILD_WAKE_WORD}>)

target_include_directories(xiaozhi_cli PRIVATE
    src
    third_party
    third_party/cJSON
    ${OPUS_INCLUDE_DIR}
    ${MINIMP3_INCLUDE_DIR}
)

if(XZ_USE_MNN_KWS)
    target_include_directories(xiaozhi_cli PRIVATE
        ${kaldi_native_fbank_SOURCE_DIR})
endif()

if(XZ_USE_RESPEAKER_BACKEND)
    target_include_directories(xiaozhi_cli PRIVATE ${RESPEAKER_INCLUDE_DIR})
endif()

if(XZ_USE_WEBRTC_APM)
if(WEBRTC_APM_USE_PKGCONFIG)
    target_compile_options(xiaozhi_cli PRIVATE ${WEBRTC_APM_CFLAGS_OTHER})
    # webrtc-audio-processing needs abseil headers which meson installs into
    # the same prefix.
    target_include_directories(xiaozhi_cli PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/webrtc-apm-prefix/include)
    target_link_libraries(xiaozhi_cli PRIVATE PkgConfig::WEBRTC_APM)
else()
    target_include_directories(xiaozhi_cli PRIVATE ${WEBRTC_APM_INCLUDE_DIR})
    if(WEBRTC_APM_ABSL_INCLUDE_DIR)
        target_include_directories(xiaozhi_cli PRIVATE ${WEBRTC_APM_ABSL_INCLUDE_DIR})
    endif()
    target_link_libraries(xiaozhi_cli PRIVATE ${WEBRTC_APM_LIBRARY})
endif()
endif()

if(XZ_USE_RESPEAKER_BACKEND)
    target_link_libraries(xiaozhi_cli PRIVATE
        ${RESPEAKER_LIBRARY} ${ASOUND_LIBRARY} ${CMAKE_DL_LIBS})
    if(SNOWBOY_LIBRARY)
        target_link_libraries(xiaozhi_cli PRIVATE ${SNOWBOY_LIBRARY})
    endif()
endif()

if(XZ_BUILD_WAKE_WORD)
    target_include_directories(xiaozhi_cli PRIVATE ${SHERPA_INCLUDE_DIR})
    target_link_libraries(xiaozhi_cli PRIVATE ${SHERPA_LIBRARY})
endif()

if(XZ_USE_MNN_KWS)
    target_link_libraries(xiaozhi_cli PRIVATE kws_mnn_mnn kaldi-native-fbank-core)
endif()

# Standalone i2c register dump tool for debugging the R1 codecs (ES7243 / AK7755)
# from user space. Needs root (/dev/i2c-N). No audio backend dependency.
add_executable(xz_i2creg tools/i2creg.c)

target_link_libraries(xiaozhi_cli PRIVATE
    ${OPUS_LIBRARY}
)

# OpenSSL: prefer explicitly-provided (Android cross) over find_package.
if(OPENSSL_SSL_LIBRARY AND OPENSSL_CRYPTO_LIBRARY)
    target_include_directories(xiaozhi_cli PRIVATE ${OPENSSL_INCLUDE_DIR})
    target_link_libraries(xiaozhi_cli PRIVATE
        ${OPENSSL_SSL_LIBRARY} ${OPENSSL_CRYPTO_LIBRARY})
else()
    find_package(OpenSSL REQUIRED)
    target_link_libraries(xiaozhi_cli PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

find_package(Threads REQUIRED)
target_link_libraries(xiaozhi_cli PRIVATE Threads::Threads)

# Android: link OpenSL ES.
if(ANDROID)
    target_link_libraries(xiaozhi_cli PRIVATE OpenSLES log)
endif()
