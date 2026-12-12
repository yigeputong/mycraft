# ============================================================
# 单元测试：一个模块一个可执行文件，CTest 统一入口。
#
# 刻意不合并成一个大 exe：某模块编不过时其余模块照样能跑，ctest -R 也能只跑一块。
# 这里的测试全部是纯 CPU、无窗口的；需要 GPU 与交换链的部分留给 mc-smoke。
# ============================================================

# Debian/Ubuntu 的 doctest-dev 只有头文件、不带 CMake 包配置（vcpkg 才带）。
# 先按 CONFIG 找，找不到就退化为头文件 include 目录的 INTERFACE 目标。
find_package(doctest CONFIG QUIET)
if(NOT doctest_FOUND)
    find_path(DOCTEST_INCLUDE_DIR doctest/doctest.h REQUIRED)
    add_library(doctest::doctest INTERFACE IMPORTED)
    set_target_properties(doctest::doctest PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${DOCTEST_INCLUDE_DIR}")
endif()

# 统一的构建规则：doctest 主函数由每个 .cpp 自己提供（DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN），
# 这样模块之间不共享一个 main，也不会因为某个模块少链了东西而全部失败。
function(mc_add_unit_test name)
    add_executable(mc-test-${name} ${CMAKE_CURRENT_SOURCE_DIR}/${name}_tests.cpp)
    target_link_libraries(mc-test-${name}
        PRIVATE
            doctest::doctest
            ${ARGN}
            project_options
            project_sanitizer
    )
    # 资产测试要读真实 PNG / JSON：直接指向源码目录，避免往构建目录拷一份。
    target_compile_definitions(mc-test-${name} PRIVATE
        MC_TEST_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
    )
    add_test(NAME ${name} COMMAND mc-test-${name})
endfunction()

# core / ecs / platform / data 只依赖永远存在的 mce-core 与 mce-data。
mc_add_unit_test(core mc)
mc_add_unit_test(ecs mc)
mc_add_unit_test(platform mc)
mc_add_unit_test(data mc)

# asset 需要贴图解码（mce-asset），scene 只需要 rhi 头——两者都只在图形后端开启时存在。
if(TARGET mce-asset)
    mc_add_unit_test(asset mce-asset mce-data)
    # glTF 解析在同一层：坏文件必须给错误而不是崩溃。
    mc_add_unit_test(gltf mce-asset)
endif()
if(TARGET mce-rhi)
    mc_add_unit_test(scene mce-rhi)
endif()
