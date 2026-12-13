# =============================================================================
# PCH 挂载助手。
#
# 用法：在 add_library / add_executable 之后调 mc_enable_pch(<target>)。
#
# 为什么不直接在每处写 target_precompile_headers：PCH 头只有一个，而调用点在
# mycraft/、mycraft-game/、mycraft/tests/ 三个不同目录里，相对路径写法各不相同；
# 统一在这里算成绝对路径，子目录调用不会指错文件。
#
# 不挂 PCH 的 target（有意为之）：只有一个 .cpp 的 target（mc-data / mc-net /
# mc-window / mc-rhi-impl / mc-rhi-gl / mc-rhi-vk / mc-ui / mc-smoke / 单文件单测）。
# 那些 target 编译 PCH 的开销和它省下的一次头文件解析相抵，纯亏。
# =============================================================================
get_filename_component(MYCRAFT_PCH_HEADER
    "${CMAKE_CURRENT_LIST_DIR}/../mycraft/include/MyCraft/pch.hpp" ABSOLUTE)

function(mc_enable_pch target)
    if(NOT TARGET ${target})
        # 子目录里按开关条件创建 target 时容易漏判，这里给一条能看懂的警告而不是让
        # target_precompile_headers 抛 "Cannot specify precompile headers on target ..."。
        message(WARNING "mc_enable_pch(${target})：target 不存在，已跳过")
        return()
    endif()
    target_precompile_headers(${target} PRIVATE "${MYCRAFT_PCH_HEADER}")
endfunction()
