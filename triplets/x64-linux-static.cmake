# Linux 静态三元组：第三方库静态链接，C++ 运行时也静态（-static-libstdc++）。
#
# 与 Windows 的 x64-windows-static-md 对应：程序只依赖系统 glibc / libpthread / libdl，
# 不依赖构建机上的 libstdc++ 版本，拷到别的发行版上可直接跑。
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)    # 改回 dynamic, 保留系统 glibc 动态链接
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)

set(VCPKG_CXX_FLAGS "-static-libstdc++ -static-libgcc")
set(VCPKG_C_FLAGS "")
set(VCPKG_LINKER_FLAGS "-static-libstdc++ -static-libgcc")
