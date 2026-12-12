# MyCraft 引擎的着色器构建入口。
#
# 源语言是 HLSL，用 DXC 编：Vulkan 直接吃 SPIR-V；OpenGL 再用 SPIRV-Cross 转成
# GLSL 文本（GL 的 SPIR-V 路径对"独立纹理 + 独立采样器"支持不好，两个变量落在同一个
# binding 上会被当成同一个资源，实测采到黑）。
#
# 两个变体的差别只有一处：push constant。Vulkan 有真的 push constant，OpenGL 没有，
# 要用 UBO 顶替，所以 GL 变体额外定义 USE_OPENGL。
#
# 文件名即契约：<名字>.<阶段>.hlsl 出 <名字>.<阶段>.vk.spv（Vulkan）与
# <名字>.<阶段>.gl.glsl（OpenGL），与 asset.cpp 的
# loadShader(device, backend, "<名字>", 阶段) 直接对齐。

# 找 SPIRV-Cross。只有 OpenGL 变体需要它：GL 的 SPIR-V 路径对"独立的纹理与采样器"
# 支持不好（两个变量落在同一个 binding 上会被驱动当成同一个资源），转成 GLSL 文本
# 就回到了"合成一个 sampler2DArray"的常规形态。
function(mc_find_spirv_cross out_var)
    if(MC_SPIRV_CROSS_EXECUTABLE)
        set(${out_var} ${MC_SPIRV_CROSS_EXECUTABLE} PARENT_SCOPE)
        return()
    endif()
    find_program(MC_SPIRV_CROSS_EXECUTABLE
        NAMES spirv-cross spirv-cross.exe
        HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin" "$ENV{DXC_PATH}" /usr/local/bin
    )
    set(${out_var} ${MC_SPIRV_CROSS_EXECUTABLE} PARENT_SCOPE)
endfunction()
function(mc_find_dxc out_var)
    if(MC_DXC_EXECUTABLE)
        set(${out_var} ${MC_DXC_EXECUTABLE} PARENT_SCOPE)
        return()
    endif()
    find_program(MC_DXC_EXECUTABLE
        NAMES dxc dxc.exe
        HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin" "$ENV{DXC_PATH}" /usr/local/bin
    )
    set(${out_var} ${MC_DXC_EXECUTABLE} PARENT_SCOPE)
endfunction()

# 阶段名 -> DXC 的 profile。
function(mc_shader_profile stage out_var)
    if(stage STREQUAL "vert")
        set(profile vs_6_0)
    elseif(stage STREQUAL "frag")
        set(profile ps_6_0)
    elseif(stage STREQUAL "comp")
        set(profile cs_6_0)
    elseif(stage STREQUAL "geom")
        set(profile gs_6_0)
    elseif(stage STREQUAL "tesc")
        set(profile hs_6_0)
    elseif(stage STREQUAL "tese")
        set(profile ds_6_0)
    else()
        message(FATAL_ERROR "着色器阶段不认识：${stage}（支持 vert/frag/comp/geom/tesc/tese）")
    endif()
    set(${out_var} ${profile} PARENT_SCOPE)
endfunction()

# mc_add_shaders(<target>
#                SOURCES <src>...
#                [OUTPUT_DIR <dir>]     产物放哪，默认 ${CMAKE_CURRENT_BINARY_DIR}/shaders
#                [VARIANTS vk gl]       默认两个都要
#                [DEFINES <d>...]       额外的 -D
#                [INCLUDES <dir>...]    额外的 -I)
#
# 产物顺手挂到 <target> 上（靠 <target>-shaders 这个自定义目标），调用方不用再
# 自己 add_dependencies。
function(mc_add_shaders target)
    cmake_parse_arguments(ARG "" "OUTPUT_DIR" "SOURCES;VARIANTS;DEFINES;INCLUDES" ${ARGN})
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "mc_add_shaders(${target}) 没给 SOURCES")
    endif()

    mc_find_dxc(MC_DXC)
    if(NOT MC_DXC)
        message(FATAL_ERROR "没找到 dxc（Windows 用 dxc.exe；Linux/macOS 在 LunarG Vulkan SDK 的 bin/ 下，设 VULKAN_SDK 或 MC_DXC_EXECUTABLE）")
    endif()

    if(NOT ARG_OUTPUT_DIR)
        set(ARG_OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/shaders)
    endif()
    if(NOT ARG_VARIANTS)
        set(ARG_VARIANTS vk gl)
    endif()

    set(outputs "")
    foreach(src IN LISTS ARG_SOURCES)
        get_filename_component(src_path ${src} ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
        # 必须有 .hlsl 后缀：<名字>.<阶段>.hlsl
        if(NOT src_path MATCHES "\\.hlsl$")
            message(FATAL_ERROR "着色器源必须是 .hlsl：${src}")
        endif()
        get_filename_component(src_name ${src_path} NAME)
        string(REGEX REPLACE "\\.hlsl$" "" shader_stem ${src_name})
        string(REGEX REPLACE "^.*\\.([A-Za-z]+)$" "\\1" stage ${shader_stem})
        if(stage STREQUAL shader_stem)
            message(FATAL_ERROR "着色器文件名要写成 <名字>.<阶段>.hlsl：${src_name}")
        endif()
        mc_shader_profile(${stage} profile)

        foreach(variant IN LISTS ARG_VARIANTS)
            if(variant STREQUAL "vk")
                set(extra_flags -fspv-target-env=vulkan1.2)
            elseif(variant STREQUAL "gl")
                # OpenGL 没有 push constant，着色器里用 USE_OPENGL 把它换成 UBO。
                set(extra_flags -DUSE_OPENGL=1)
            else()
                message(FATAL_ERROR "变体只有 vk / gl：${variant}")
            endif()

            set(include_flags "")
            foreach(dir IN LISTS ARG_INCLUDES)
                list(APPEND include_flags -I${dir})
            endforeach()
            set(define_flags "")
            foreach(def IN LISTS ARG_DEFINES)
                list(APPEND define_flags -D${def})
            endforeach()

            if(variant STREQUAL "gl")
                # GL：DXC 先出 SPIR-V，再让 SPIRV-Cross 转 GLSL 文本。多一步是因为
                # GL 的 SPIR-V 路径对独立纹理/采样器支持不好。
                mc_find_spirv_cross(MC_CROSS)
                if(NOT MC_CROSS)
                    message(FATAL_ERROR "没找到 spirv-cross（LunarG Vulkan SDK 自带；设 VULKAN_SDK 或 MC_SPIRV_CROSS_EXECUTABLE）")
                endif()
                # 中间产物放到单独的目录：OUTPUT_DIR 会被整目录拷到 exe 旁边，
                # 这些 .gl.spv 只是给 spirv-cross 的临时输入，不该出现在资产里。
                set(spv_file ${CMAKE_CURRENT_BINARY_DIR}/shader_intermediate/${shader_stem}.gl.spv)
                set(out_file ${ARG_OUTPUT_DIR}/${shader_stem}.gl.glsl)
                add_custom_command(
                    OUTPUT ${out_file}
                    COMMAND ${CMAKE_COMMAND} -E make_directory ${ARG_OUTPUT_DIR}
                    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/shader_intermediate
                    COMMAND ${MC_DXC} -T ${profile} -E main -spirv ${extra_flags}
                            ${define_flags} ${include_flags} ${src_path} -Fo ${spv_file}
                    COMMAND ${MC_CROSS} ${spv_file} --output ${out_file} --version 460
                    DEPENDS ${src_path}
                    BYPRODUCTS ${spv_file}
                    COMMENT "dxc + spirv-cross ${shader_stem} -> gl.glsl"
                    VERBATIM
                )
            else()
                set(out_file ${ARG_OUTPUT_DIR}/${shader_stem}.${variant}.spv)
                add_custom_command(
                    OUTPUT ${out_file}
                    COMMAND ${CMAKE_COMMAND} -E make_directory ${ARG_OUTPUT_DIR}
                    COMMAND ${MC_DXC} -T ${profile} -E main -spirv ${extra_flags}
                            ${define_flags} ${include_flags} ${src_path} -Fo ${out_file}
                    DEPENDS ${src_path}
                    COMMENT "dxc ${shader_stem} -> ${variant}.spv"
                    VERBATIM
                )
            endif()
            list(APPEND outputs ${out_file})
        endforeach()
    endforeach()

    add_custom_target(${target}-hlsl DEPENDS ${outputs})
    add_dependencies(${target} ${target}-hlsl)
    set(${target}_SHADER_OUTPUTS ${outputs} PARENT_SCOPE)
endfunction()
