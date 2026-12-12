# Linux/musl 交叉工具链（vcpkg 的 x64-linux-musl-static 三元组通过 CHAINLOAD 引入）。
#
# 优先使用 musl-cross 的 x86_64-linux-musl-gcc；没有的话退回 Ubuntu 的 musl-gcc
# 包装器（apt install musl-tools）。musl 编译出来的二进制不依赖 glibc，
# 拷到任何 Linux 发行版都能跑，这是它比 glibc 静态链接更可靠的地方。
if(DEFINED ENV{MUSL_CROSS_ROOT} AND EXISTS "$ENV{MUSL_CROSS_ROOT}/bin")
    set(_musl_bin "$ENV{MUSL_CROSS_ROOT}/bin")
    set(CMAKE_C_COMPILER "${_musl_bin}/x86_64-linux-musl-gcc")
    set(CMAKE_CXX_COMPILER "${_musl_bin}/x86_64-linux-musl-g++")
    set(CMAKE_FIND_ROOT_PATH "$ENV{MUSL_CROSS_ROOT}")
    set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
    set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
    set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
else()
    find_program(_musl_gcc x86_64-linux-musl-gcc)
    find_program(_musl_gxx x86_64-linux-musl-g++)
    if(_musl_gcc AND _musl_gxx)
        set(CMAKE_C_COMPILER "${_musl_gcc}")
        set(CMAKE_CXX_COMPILER "${_musl_gxx}")
    else()
        find_program(_musl_wrapper musl-gcc)
        find_program(_musl_cxx_wrapper musl-g++)
        if(_musl_wrapper AND _musl_cxx_wrapper)
            set(CMAKE_C_COMPILER "${_musl_wrapper}")
            set(CMAKE_CXX_COMPILER "${_musl_cxx_wrapper}")
        else()
            message(FATAL_ERROR "找不到 musl 工具链：装 musl-tools（musl-gcc），或设置 MUSL_CROSS_ROOT 指向 musl-cross 安装目录")
        endif()
    endif()
endif()

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
# 全部静态，只保留 libc 的 musl 实现（静态进来），产物无 glibc 依赖。
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-static")
