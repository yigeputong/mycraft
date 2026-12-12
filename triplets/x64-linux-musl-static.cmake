# Linux/musl 全静态三元组：所有第三方库静态，glibc 完全不参与（libc 用 musl 静态版本）。
#
# 和 x64-linux-static 的区别：那个只静态第三方库 + libstdc++，libc 仍是 glibc；
# 这个用 musl 工具链，产物不依赖任何 glibc 符号，能跑在任意发行版上。
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/../cmake/toolchains/linux-musl.cmake")

# vcpkg 要求 C/CXX flags 同时给；musl 下把 libstdc++ 也静态进产物。
set(VCPKG_C_FLAGS "-static")
set(VCPKG_CXX_FLAGS "-static")
set(VCPKG_LINKER_FLAGS "-static")
