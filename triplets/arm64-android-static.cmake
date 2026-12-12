# Android 静态三元组：第三方库静态，C++ 运行时用 NDK 的 c++_static。
#
# 需要环境变量 ANDROID_NDK_HOME（或 VCPKG_ANDROID_NDK）指向 NDK，
# 例如 /opt/android-ndk 或 $HOME/Android/Sdk/ndk/27.x。
# 目标 ABI：arm64-v8a，API 21（0.5.0 的引擎与游戏都按这个基线写）。
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Android)
set(VCPKG_CMAKE_SYSTEM_VERSION 28)
set(VCPKG_OSX_ARCHITECTURES "")

if(NOT DEFINED VCPKG_CHAINLOAD_TOOLCHAIN_FILE)
    if(DEFINED ENV{ANDROID_NDK_HOME})
        set(_mc_ndk "$ENV{ANDROID_NDK_HOME}")
    elseif(DEFINED ENV{VCPKG_ANDROID_NDK})
        set(_mc_ndk "$ENV{VCPKG_ANDROID_NDK}")
    else()
        message(FATAL_ERROR "arm64-android-static 需要 ANDROID_NDK_HOME（或 VCPKG_ANDROID_NDK）")
    endif()
    set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${_mc_ndk}/build/cmake/android.toolchain.cmake")
endif()

list(APPEND VCPKG_CMAKE_CONFIGURE_OPTIONS
    "-DANDROID_ABI=arm64-v8a"
    "-DANDROID_PLATFORM=android-28"
    "-DANDROID_STL=c++_static"
)
