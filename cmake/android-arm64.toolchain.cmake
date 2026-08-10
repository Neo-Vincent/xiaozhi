# Android NDK toolchain for arm64-v8a (aarch64) - modern phones/tablets.
# Usage:
#   cmake -B build-android -DCMAKE_TOOLCHAIN_FILE=cmake/android-arm64.toolchain.cmake
#
# Requires ANDROID_NDK environment variable or -DANDROID_NDK=<path>.

set(ANDROID_PLATFORM "android-22")          # minSdk (aarch64 bionic >= 21)
set(ANDROID_ABI "arm64-v8a")                # aarch64
set(ANDROID_STL "c++_shared")

if(NOT DEFINED ANDROID_NDK)
    if(DEFINED ENV{ANDROID_NDK})
        set(ANDROID_NDK "$ENV{ANDROID_NDK}")
    elseif(DEFINED ENV{ANDROID_NDK_HOME})
        set(ANDROID_NDK "$ENV{ANDROID_NDK_HOME}")
    else()
        message(FATAL_ERROR "Set ANDROID_NDK to your Android NDK path")
    endif()
endif()

include(${ANDROID_NDK}/build/cmake/android.toolchain.cmake)
