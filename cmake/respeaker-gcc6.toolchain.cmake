# Cross toolchain for the Seeed ReSpeaker Core v2 (RK3229, armv7, Debian 9 /
# glibc 2.24) that EXACTLY matches the board (GCC 6.3.0 / libstdc++
# GLIBCXX_3.4.22), so objects built here link/run on the board without the
# glibc/libstdc++ skew of a modern cross toolchain.
#
# Set up the toolchain first (defaults to <repo>/toolchain/gcc6):
#   respeaker/setup_gcc6_toolchain.sh
#
# Usage:
#   XC6=$PWD/toolchain/gcc6 \
#   LD_LIBRARY_PATH=$XC6/usr/lib/x86_64-linux-gnu:$XC6/usr/lib \
#   cmake -B build-respeaker-kws \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/respeaker-gcc6.toolchain.cmake \
#         -DCMAKE_BUILD_TYPE=Release
#
# NOTE: the sysroot is the prefix itself (Debian's cross libc.so linker script
# uses absolute /usr/arm-linux-gnueabihf/lib paths).

set(CMAKE_SYSTEM_NAME Linux)
# MNN's CMake only builds the arm32 NEON kernels when this matches ^armv7.
set(CMAKE_SYSTEM_PROCESSOR armv7)

set(_XC6_DEFAULT "${CMAKE_CURRENT_LIST_DIR}/../toolchain/gcc6")
set(XC6 "${_XC6_DEFAULT}" CACHE PATH "GCC 6.3 arm-linux-gnueabihf prefix")

set(CMAKE_C_COMPILER "${XC6}/usr/bin/arm-linux-gnueabihf-gcc-6")
set(CMAKE_CXX_COMPILER "${XC6}/usr/bin/arm-linux-gnueabihf-g++-6")
set(CMAKE_SYSROOT "${XC6}")

set(CMAKE_FIND_ROOT_PATH "${XC6}/usr/arm-linux-gnueabihf")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Cortex-A7 has NEON.
set(_ARM_FLAGS "-march=armv7-a -mfpu=neon -mfloat-abi=hard")
set(CMAKE_C_FLAGS_INIT "${_ARM_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${_ARM_FLAGS}")

# MNN: target armv7 NEON, no x86 SSE, no ARMv8.2 FP16.
set(MNN_USE_SSE OFF CACHE BOOL "" FORCE)
set(MNN_ARM82 OFF CACHE BOOL "" FORCE)
set(MNN_SUPPORT_FP16_ARMV7 OFF CACHE BOOL "" FORCE)