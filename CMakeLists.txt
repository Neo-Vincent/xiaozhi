cmake_minimum_required(VERSION 3.16)
project(xiaozhi_cli C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

option(XZ_BUILD_WAKE_WORD "Build with sherpa-onnx wake word support" ON)
# Audio backend: prefer ALSA (works on Linux and on Android devices with
# world-accessible /dev/snd). Set XZ_USE_OPENSL=ON to use OpenSL ES instead
# (only valid on Android).
option(XZ_USE_ALSA "Use ALSA audio backend" ON)
option(XZ_USE_OPENSL "Use OpenSL ES audio backend (Android only)" OFF)

if(XZ_USE_ALSA AND XZ_USE_OPENSL)
    message(FATAL_ERROR "Choose only one audio backend")
endif()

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

# libmad (MP3 decode)
find_path(MAD_INCLUDE_DIR mad.h
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mad-prefix/include)
find_library(MAD_LIBRARY mad
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mad-prefix/lib)
if(NOT MAD_INCLUDE_DIR OR NOT MAD_LIBRARY)
    message(FATAL_ERROR "libmad not found; run scripts/build_libmad.sh host")
endif()

# webrtc-audio-processing (AEC3)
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

if(XZ_USE_ALSA)
    find_path(ALSA_INCLUDE_DIR alsa/asoundlib.h)
    if(CMAKE_CROSSCOMPILING)
        # On Android, link against the device's /system/lib/libasound.so
        # (no libasound-dev needed at build time).
        find_library(ALSA_LIBRARY asound
            PATHS /system/lib ${CMAKE_CURRENT_SOURCE_DIR}/third_party/alsa-prefix/lib)
        if(NOT ALSA_INCLUDE_DIR OR NOT ALSA_LIBRARY)
            message(FATAL_ERROR "ALSA headers/lib not found for cross build")
        endif()
    else()
        find_library(ALSA_LIBRARY asound)
        if(NOT ALSA_INCLUDE_DIR OR NOT ALSA_LIBRARY)
            message(FATAL_ERROR "ALSA not found; install libasound2-dev")
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
set(XZ_SOURCES
    src/main.cc
    src/app.cc
    src/config.cc
    src/config_server.cc
    src/http_server.cc
    src/system_info.cc
    src/websocket.cc
    src/protocol.cc
    src/log.cc
    src/opus_codec.cc
    src/aec.cc
    src/resampler.cc
    src/vad.cc
    src/audio_io.cc
    src/mcp/mcp_server.cc
    src/mcp/http_stream.cc
    src/mcp/media_player_impl.cc
    src/mcp/bluetooth.cc
    src/mcp/bluetooth_stub.cc
    src/mcp/tools/bluetooth_tool.cc
    src/mcp/tools/music_tool.cc
    src/mcp/tools/volume_tool.cc
    third_party/cJSON/cJSON.c
)

if(XZ_USE_OPENSL)
    list(APPEND XZ_SOURCES src/audio_io_opensl.cc)
    target_compile_definitions(xiaozhi_cli PRIVATE XZ_USE_OPENSL_BACKEND)
else()
    list(APPEND XZ_SOURCES src/audio_io_alsa.cc)
endif()

if(XZ_BUILD_WAKE_WORD)
    list(APPEND XZ_SOURCES src/wake_word_sherpa.cc)
endif()

add_executable(xiaozhi_cli ${XZ_SOURCES})

# Let src/vad.cc know whether sherpa-onnx (neural VAD) is compiled in.
target_compile_definitions(xiaozhi_cli PRIVATE
    XZ_BUILD_WAKE_WORD=$<BOOL:${XZ_BUILD_WAKE_WORD}>)

target_include_directories(xiaozhi_cli PRIVATE
    src
    third_party
    third_party/cJSON
    ${OPUS_INCLUDE_DIR}
    ${MAD_INCLUDE_DIR}
)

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

if(XZ_BUILD_WAKE_WORD)
    target_include_directories(xiaozhi_cli PRIVATE ${SHERPA_INCLUDE_DIR})
    target_link_libraries(xiaozhi_cli PRIVATE ${SHERPA_LIBRARY})
endif()

if(XZ_USE_ALSA)
    target_include_directories(xiaozhi_cli PRIVATE ${ALSA_INCLUDE_DIR})
    target_link_libraries(xiaozhi_cli PRIVATE ${ALSA_LIBRARY})
endif()

# Standalone audio-path test tool (ALSA only). Used to isolate the R1 speaker
# chain from the xiaozhi protocol / TTS / music stack.
if(XZ_USE_ALSA)
    add_executable(xz_audio_test tools/audio_test.cc src/resampler.cc)
    target_include_directories(xz_audio_test PRIVATE ${ALSA_INCLUDE_DIR} src)
    target_link_libraries(xz_audio_test PRIVATE ${ALSA_LIBRARY})

    # Standalone microphone capture test tool (ALSA only). Records with a live
    # per-channel level meter, a poll() timeout so a stalled device never hangs,
    # and WAV output. Use it to verify the mic path in isolation.
    add_executable(xz_mic_test tools/mic_test.cc)
    target_include_directories(xz_mic_test PRIVATE ${ALSA_INCLUDE_DIR})
    target_link_libraries(xz_mic_test PRIVATE ${ALSA_LIBRARY})

    # Tiny i2c register dump tool for debugging the R1 codecs (ES7243 / AK7755)
    # from user space. Needs root (/dev/i2c-N). No ALSA dependency.
    add_executable(xz_i2creg tools/i2creg.c)

    # Capture-path verification tool: drives the same AlsaAudioIO the CLI/APK
    # uses and prints per-second peak/RMS of the delivered frames.
    add_executable(xz_cap_test tools/test_capture.cc
        src/audio_io.cc src/audio_io_alsa.cc src/resampler.cc)
    target_include_directories(xz_cap_test PRIVATE ${ALSA_INCLUDE_DIR} src)
    target_link_libraries(xz_cap_test PRIVATE ${ALSA_LIBRARY})
endif()

target_link_libraries(xiaozhi_cli PRIVATE
    ${OPUS_LIBRARY}
    ${MAD_LIBRARY}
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

# Android: link OpenSL ES if requested.
if(ANDROID AND XZ_USE_OPENSL)
    target_link_libraries(xiaozhi_cli PRIVATE OpenSLES)
endif()
if(ANDROID)
    target_link_libraries(xiaozhi_cli PRIVATE log)
endif()
