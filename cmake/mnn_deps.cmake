# Fetch and expose MNN for the MNN KWS (src/kws_mnn) and MNN Silero VAD
# (src/vad_mnn). Included by the CLI (CMakeLists.txt), the Android JNI lib
# (android/CMakeLists.txt) and the wake_test tool (tools/wake_test), so the
# FetchContent/option setup lives in one place.
#
# Defines the INTERFACE target `mnn_deps` carrying MNN's include dirs and the
# static MNN lib. When XZ_MNN_WITH_FBANK is ON it also fetches
# kaldi-native-fbank (the KWS feature extractor) and exposes
# `kaldi-native-fbank-core`.
#
# Set FETCHCONTENT_SOURCE_DIR_MNN / FETCHCONTENT_SOURCE_DIR_KALDI_NATIVE_FBANK to
# reuse existing checkouts.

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
# ReSpeaker / R1). MNN's CMake otherwise builds x86 SSE kernels if the cross
# build's processor is not detected as arm.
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
add_library(mnn_deps INTERFACE)
target_link_libraries(mnn_deps INTERFACE MNN)
target_include_directories(mnn_deps INTERFACE
    ${MNN_SOURCE_DIR}/include
    ${MNN_SOURCE_DIR}/source
    ${MNN_SOURCE_DIR}/express
    ${MNN_SOURCE_DIR}/tools
    ${MNN_SOURCE_DIR}/codegen)

if(XZ_MNN_WITH_FBANK)
    set(KALDI_NATIVE_FBANK_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(KALDI_NATIVE_FBANK_BUILD_PYTHON OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(kaldi_native_fbank
        GIT_REPOSITORY https://github.com/csukuangfj/kaldi-native-fbank.git
        GIT_TAG v1.22.3)
    FetchContent_MakeAvailable(kaldi_native_fbank)
endif()
