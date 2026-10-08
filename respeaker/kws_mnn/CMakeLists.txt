# Cross-build the MNN + kaldi-native-fbank static libraries for the ReSpeaker
# Core v2, using the GCC 6.3 toolchain that matches the board
# (cmake/respeaker-gcc6.toolchain.cmake). The staged archives + headers are
# shipped to the board, where the natively-built xiaozhi_cli links them and runs
# the MNN keyword spotter IN-PROCESS (no helper process, no onnxruntime).
#
#   XC6=$PWD/toolchain/gcc6 \
#   LD_LIBRARY_PATH=$XC6/usr/lib/x86_64-linux-gnu:$XC6/usr/lib \
#   cmake -S respeaker/kws_mnn -B build-respeaker-kws \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/respeaker-gcc6.toolchain.cmake \
#         -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-respeaker-kws -j
#
# Output: build-respeaker-kws/stage/{lib,include}
#
# Set FETCHCONTENT_SOURCE_DIR_MNN / FETCHCONTENT_SOURCE_DIR_KALDI_NATIVE_FBANK
# to reuse existing checkouts instead of re-downloading.
cmake_minimum_required(VERSION 3.16)
project(kws_mnn_deps CXX C)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "static deps" FORCE)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Threads REQUIRED)

# ------------------------------------------------------------------ MNN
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
set(MNN_USE_SSE OFF CACHE BOOL "" FORCE)
set(MNN_ARM82 OFF CACHE BOOL "" FORCE)
set(MNN_SUPPORT_FP16_ARMV7 OFF CACHE BOOL "" FORCE)

include(FetchContent)
FetchContent_Declare(MNN
    URL https://github.com/alibaba/MNN/archive/refs/tags/3.6.1.tar.gz
    URL_HASH SHA256=4b6065c4e2674318f5bf1dc75836ce4d30c17bfe598c4a1b11b7d0b2092b06e6
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(MNN)

# -------------------------------------------------- kaldi-native-fbank
set(KALDI_NATIVE_FBANK_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(KALDI_NATIVE_FBANK_BUILD_PYTHON OFF CACHE BOOL "" FORCE)
FetchContent_Declare(kaldi_native_fbank
    GIT_REPOSITORY https://github.com/csukuangfj/kaldi-native-fbank.git
    GIT_TAG v1.22.3)
FetchContent_MakeAvailable(kaldi_native_fbank)

# Stage the archives + headers for deployment to the board.
set(STAGE_DIR "${CMAKE_BINARY_DIR}/stage")
add_custom_target(stage ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "${STAGE_DIR}/lib" "${STAGE_DIR}/include"
    COMMAND ${CMAKE_COMMAND} -E copy
            "$<TARGET_FILE:MNN>" "${STAGE_DIR}/lib/libMNN.a"
    COMMAND ${CMAKE_COMMAND} -E copy
            "$<TARGET_FILE:kaldi-native-fbank-core>"
            "${STAGE_DIR}/lib/libkaldi-native-fbank-core.a"
    COMMAND ${CMAKE_COMMAND} -E copy
            "$<TARGET_FILE:kissfft>"
            "${STAGE_DIR}/lib/libkissfft-float.a"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${MNN_SOURCE_DIR}/include" "${STAGE_DIR}/include"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${kaldi_native_fbank_SOURCE_DIR}/kaldi-native-fbank/csrc"
            "${STAGE_DIR}/include/kaldi-native-fbank/csrc"
    DEPENDS MNN kaldi-native-fbank-core kissfft
    COMMENT "Staging MNN + kaldi-native-fbank for the ReSpeaker board")