# Linux 静态三元组：第三方库静态链接，C++ 运行时也静态（-static-libstdc++）。
#
# 与 Windows 的 x64-windows-static-md 对应：程序只依赖系统 glibc / libpthread / libdl，
# 不依赖构建机上的 libstdc++ 版本，拷到别的发行版上可直接跑。
#
# 字段照 vcpkg/triplets/community/x64-linux-release.cmake 来：
#   CRT_LINKAGE 必须是 dynamic（Linux 没有 MSVC CRT 可静态；写成 static 会让
#   dbus 等 port 的 platform 表达式判定成 staticcrt，直接拒绝构建）。
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
# 只编 release：省一半依赖构建时间；本三元组用于"发布/验证静态产物"。
set(VCPKG_BUILD_TYPE release)

# C++ 运行时静态由编译器驱动参数保证（vcpkg 端口自身也带上，避免端口里的
# 可执行工具动态链 libstdc++）。
# vcpkg 要求 C/CXX flags 同时给（both-or-neither），C 侧只需要静态 libgcc。
set(VCPKG_C_FLAGS "-static-libgcc")
set(VCPKG_CXX_FLAGS "-static-libstdc++ -static-libgcc")
set(VCPKG_LINKER_FLAGS "-static-libstdc++ -static-libgcc")
