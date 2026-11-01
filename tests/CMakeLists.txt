# Protocol / Opus unit tests (host).
cmake_minimum_required(VERSION 3.16)
project(xiaozhi_cli_tests C CXX)

set(CMAKE_CXX_STANDARD 17)

# Opt-in ThreadSanitizer build for the cross-thread regression tests
# (concurrent Process/Reset, CurrentUrl writers vs readers, config saves vs
# engine reads). Configure with: cmake -B build-tests-tsan -S tests -DXZ_TEST_TSAN=ON
option(XZ_TEST_TSAN "Build the test suite with ThreadSanitizer" OFF)
if(XZ_TEST_TSAN)
    add_compile_options(-fsanitize=thread -g -O1)
    add_link_options(-fsanitize=thread)
endif()

find_package(Threads REQUIRED)

find_path(OPUS_INCLUDE_DIR opus.h
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/local-prefix/include)
find_library(OPUS_LIBRARY opus
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/local-prefix/lib)
if(NOT OPUS_INCLUDE_DIR OR NOT OPUS_LIBRARY)
    message(FATAL_ERROR "libopus not found")
endif()

add_executable(protocol_test protocol_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/opus_codec.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON/cJSON.c)
target_include_directories(protocol_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON
    ${OPUS_INCLUDE_DIR})
target_link_libraries(protocol_test PRIVATE ${OPUS_LIBRARY})

add_executable(resampler_test resampler_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/resampler.cc)
target_include_directories(resampler_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src)

# LogStore rolling buffer test.
add_executable(log_store_test log_store_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/log_store.cc)
target_include_directories(log_store_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src)
add_test(NAME log_store_test COMMAND log_store_test)

# MCP server + tools test.
add_executable(mcp_test mcp_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/mcp_server.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/tools/music_tool.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/tools/volume_tool.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/tools/led_tool.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/tools/device_tool.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/tools/session_tool.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/tools/wifi_tool.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/tools/timer_tool.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/timer.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/log.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON/cJSON.c)
target_include_directories(mcp_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON)
add_test(NAME mcp_test COMMAND mcp_test)

# TimerScheduler (self.timer.* backing store).
add_executable(timer_test timer_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/timer.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON/cJSON.c)
target_include_directories(timer_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON)
add_test(NAME timer_test COMMAND timer_test)

# Music player test (needs minimp3).
find_path(MINIMP3_TEST_INCLUDE_DIR minimp3.h
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/minimp3)
if(MINIMP3_TEST_INCLUDE_DIR)
    add_executable(music_player_test music_player_test.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/media_player_impl.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/http_stream.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/led.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/resampler.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/log.cc)
    target_include_directories(music_player_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${MINIMP3_TEST_INCLUDE_DIR})
    target_link_libraries(music_player_test PRIVATE pthread)
    add_test(NAME music_player_test COMMAND music_player_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../test_data/tone.mp3)
endif()

enable_testing()
add_test(NAME protocol_test COMMAND protocol_test)
add_test(NAME resampler_test COMMAND resampler_test)

# Protocol binary-frame boundary regression (v2 32-bit overflow fix). Links the
# real Protocol + WebSocket so ValidV2Frame/ValidV3Frame are exercised.
find_package(OpenSSL REQUIRED)
add_executable(protocol_boundary_test protocol_boundary_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/protocol.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/websocket.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/log.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON/cJSON.c)
target_include_directories(protocol_boundary_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON)
target_link_libraries(protocol_boundary_test PRIVATE ${OPENSSL_CRYPTO_LIBRARY} ${OPENSSL_SSL_LIBRARY} Threads::Threads)
add_test(NAME protocol_boundary_test COMMAND protocol_boundary_test)

# Validated device state machine.
add_executable(state_machine_test state_machine_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/state_machine.cc)
target_include_directories(state_machine_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src)
add_test(NAME state_machine_test COMMAND state_machine_test)

# OpenSL playback locking discipline (Android-only backend, so this inspects the
# source to guard against re-introducing the KeepPlaybackAlive self-deadlock).
add_executable(opensl_lock_discipline_test opensl_lock_discipline_test.cc)
add_test(NAME opensl_lock_discipline_test
    COMMAND opensl_lock_discipline_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/audio_io_opensl.cc)

# AEC echo-suppression test (requires webrtc-audio-processing; run on host with
# captured mic+ref files, or on the R1 with echo_cap.raw + ref.raw).
add_executable(aec_rtl_test aec_rtl_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/aec.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/log.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/resampler.cc)
target_include_directories(aec_rtl_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/webrtc-apm-prefix/include/webrtc-audio-processing-1)
find_library(WEBRTC_APM_HOST_LIBRARY NAMES webrtc-audio-processing-1
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/webrtc-apm-prefix/lib/x86_64-linux-gnu
          ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/webrtc-apm-prefix/lib)
if(WEBRTC_APM_HOST_LIBRARY)
    target_link_libraries(aec_rtl_test PRIVATE ${WEBRTC_APM_HOST_LIBRARY})
    target_include_directories(aec_rtl_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/webrtc-apm-prefix/include)
endif()

# VAD: energy-fallback decision + Process()/Reset() cross-thread serialization.
add_executable(vad_test vad_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/vad.cc)
target_include_directories(vad_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_link_libraries(vad_test PRIVATE Threads::Threads)
add_test(NAME vad_test COMMAND vad_test)

# Built-in wake words: pinyin mapping and comma-separated parsing. The model's
# tokens.txt is passed so missing pinyin tokens fail instead of silently
# disabling a wake word on-device.
add_executable(wake_word_keywords_test wake_word_keywords_test.cc)
target_include_directories(wake_word_keywords_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
add_test(NAME wake_word_keywords_test
    COMMAND wake_word_keywords_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../models/kws-zipformer-wenetspeech-3.3M-MNN/tokens.txt)

# Continuous-conversation uplink gate (sustained onset / max-turn cooldown).
add_executable(uplink_gate_test uplink_gate_test.cc)
target_include_directories(uplink_gate_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
add_test(NAME uplink_gate_test COMMAND uplink_gate_test)

# MediaPlayer::CurrentUrl(): writer (Play) vs readers (status/decode) under
# url_mutex_, plus the atomic abort_ flag.
if(MINIMP3_TEST_INCLUDE_DIR)
    add_executable(media_player_url_test media_player_url_test.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/media_player_impl.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/http_stream.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/mcp/led.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/resampler.cc
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/log.cc)
    target_include_directories(media_player_url_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${MINIMP3_TEST_INCLUDE_DIR})
    target_link_libraries(media_player_url_test PRIVATE Threads::Threads)
    add_test(NAME media_player_url_test COMMAND media_player_url_test)
endif()

# ConfigServer: POST /config (HTTP thread) vs an engine-style reader taking the
# same shared config mutex.
add_executable(config_server_concurrency_test config_server_concurrency_test.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/config_server.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/http_server.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/config.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/log_store.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/system_info.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON/cJSON.c)
target_include_directories(config_server_concurrency_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON)
target_link_libraries(config_server_concurrency_test PRIVATE Threads::Threads)
add_test(NAME config_server_concurrency_test COMMAND config_server_concurrency_test)

