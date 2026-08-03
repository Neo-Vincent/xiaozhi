# Android NDK toolchain for ARMv7 (armeabi-v7a) - matches Phicomm R1 (Android 5.1)
# Usage:
#   cmake -B build-android -DCMAKE_TOOLCHAIN_FILE=cmake/android-armv7.toolchain.cmake
#
# Requires ANDROID_NDK environment variable or -DANDROID_NDK=<path>.

set(ANDROID_PLATFORM "android-22")          # Android 5.1 (API 22)
set(ANDROID_ABI "armeabi-v7a")              # ARMv7
set(ANDROID_STL "c++_shared")
set(ANDROID_ARM_NEON TRUE)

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
