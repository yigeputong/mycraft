# 职责：本仓库模块开关、异常/RTTI 编译定义、测试入口、依赖查找。
# 由根 CMakeLists.txt 在 add_subdirectory 之前 include。
# =============================================================================
# 2. 模块开关与依赖查找
#
# 顺序很重要：先声明"要哪些模块"，再决定"找哪些包"。
# 引擎必须能在没有 Vulkan SDK / GPU 驱动的机器上构建（服务端、数据校验工具），
# 所以图形相关的 find_package 全部挂在开关下面。
# =============================================================================
# ---- 本仓库（游戏侧）要用的模块 --------------------------------------
# 引擎自己的默认值是"全关"（见 mycraft/CMakeLists.txt 的 option），这里只是本仓库
# 这个消费者的声明。不带 FORCE，所以 `-DMC_ENABLE_IMGUI=OFF` 依然有效。
option(MC_ENABLE_WINDOW "MyCraft: 窗口与输入（SDL video）" ON)
option(MC_ENABLE_IMGUI "MyCraft: ImGui 平台层" ON)
option(MC_ENABLE_RHI_GL "MyCraft: OpenGL 4.6 后端" ON)
option(MC_ENABLE_RHI_VK "MyCraft: Vulkan 1.3 后端" ON)
option(MC_ENABLE_NET    "MyCraft: 传输层（SDL3_net）" ON)
option(MYCRAFT_BUILD_GAME "构建游戏客户端（mycraft）与单元测试" ON)
option(MYCRAFT_BUILD_TESTS "构建 RHI 冒烟测试" ON)
option(MYCRAFT_BUILD_UNIT_TESTS "构建按模块拆分的单元测试（CTest）" ON)
option(MC_ENABLE_EXCEPTIONS "允许 C++ 异常（默认关闭：引擎用 std::expected 报错）" OFF)
option(MC_ENABLE_RTTI "允许 RTTI（默认关闭：不用 dynamic_cast/typeid）" OFF)
if(NOT MC_ENABLE_EXCEPTIONS)
    # clang-cl 的驱动层不认 -fno-exceptions，要写 /EHs-c-；只看编译器 ID 会把两者搞混。
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        add_compile_options(/EHs-c-)
    else()
        add_compile_options(-fno-exceptions)
    endif()
    add_compile_definitions(_HAS_EXCEPTIONS=0)
    add_compile_definitions(JSON_NOEXCEPTION)
    add_compile_definitions(DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
endif()
if(NOT MC_ENABLE_RTTI)
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        add_compile_options(/GR-)
    else()
        add_compile_options(-fno-rtti)
    endif()
endif()
if(MYCRAFT_BUILD_UNIT_TESTS)
    # 让 ctest 的入口落在顶层：tests/ 子目录里 add_test 会自动注册上来。
    enable_testing()
endif()
set(MYCRAFT_GRAPHICS OFF)
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    set(MYCRAFT_GRAPHICS ON)
endif()
# ---- 内核：任何构建都需要 ---------------------------------------------
# SDL3 只用到它的 IO / 平台 / 计时，不碰 window 之外的东西，所以带窗口的机器和
# 纯命令行机器都能满足；nlohmann_json 是数据层的头文件库。
find_package(SDL3           CONFIG REQUIRED)
find_package(nlohmann_json  CONFIG REQUIRED)
find_package(glm            CONFIG REQUIRED)  # 数学是引擎内核依赖，不受开关影响
find_package(Threads        REQUIRED)         # 区块生成线程/日志线程：Linux 上要显式 -pthread
# ---- 图形：只有开了 RHI 才找 ------------------------------------------
if(MYCRAFT_GRAPHICS)
    # 贴图编解码（PNG/JPEG -> 2D 数组、RGBA -> PNG）。stb 只有头文件、没有
    # imported target，只能拿 ${Stb_INCLUDE_DIR} 加 include 目录。查找逻辑在
    # cmake/FindStb.cmake（vcpkg 与 dpkg 两种前缀布局共用一份）。
    find_package(Stb REQUIRED)
endif()
if(MC_ENABLE_RHI_GL)
    find_package(glad CONFIG REQUIRED)
endif()
if(MC_ENABLE_RHI_VK)
    # volk 是运行期 meta-loader，不再需要链接 vulkan-1/libvulkan。
    # 只用 vcpkg 的 vulkan-headers，不让 volk 再去拉 VULKAN_SDK 的头（两边版本不同：
    # vcpkg 装的是 vulkan-headers 1.4.363，SDK 是 1.4.370）。
    set(VOLK_PULL_IN_VULKAN OFF)
    find_package(volk CONFIG REQUIRED)
    find_package(VulkanMemoryAllocator CONFIG REQUIRED)
endif()
# ---- 网络：传输层（SDL3_net）----------------------------------------
# 拆成独立 feature 之后，headless 构建（关掉 MC_ENABLE_NET）不会拉它。
if(MC_ENABLE_NET)
    find_package(SDL3_net CONFIG REQUIRED)
endif()
