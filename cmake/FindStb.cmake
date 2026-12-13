# =============================================================================
# FindStb.cmake
#
# 为什么仓库自带这个模块：stb 是"只有头文件"的库，上游不提供 CMake 包配置。
# vcpkg 的 stb port 会装一份等价的 FindStb.cmake，但 scripts/verify-linux.sh
# 走的是"apt-get download + dpkg -x 解到私有前缀"的路线，那种布局只有
# <prefix>/include/stb_image.h，没有任何 CMake 文件，find_package(Stb) 会直接失败。
# 把模块放进仓库，两条路线（vcpkg / dpkg）用的是同一份查找逻辑。
#
# 与 vcpkg 版保持同一套契约（下游已经在用这个变量名，不能换）：
#   Stb_FOUND        是否找到
#   Stb_INCLUDE_DIR  stb_image.h / stb_image_write.h 所在目录
# =============================================================================
include(FindPackageHandleStandardArgs)

# PATH_SUFFIXES include：vcpkg 与 dpkg 两种前缀布局都落在 <prefix>/include 下。
find_path(Stb_INCLUDE_DIR
    NAMES stb_image.h stb_image_write.h
    PATH_SUFFIXES include
    DOC "stb 头文件目录"
)

# 兼容全大写写法（vcpkg 的旧文档里出现过 ${STB_INCLUDE_DIR}）。
set(STB_INCLUDE_DIR "${Stb_INCLUDE_DIR}")

find_package_handle_standard_args(Stb DEFAULT_MSG Stb_INCLUDE_DIR)
mark_as_advanced(Stb_INCLUDE_DIR)
