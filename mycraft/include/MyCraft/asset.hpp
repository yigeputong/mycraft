// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryAsset
 *
 * 资产装配：解码图片、装成数组贴图、按后端挑着色器变体。
 *
 * 这一层只做"文件 → RHI 资源"，不做缓存、不做引用计数、不做热重载。
 *
 * ## 线程安全
 *
 * loadImage() 是纯函数，可并发调用。createTextureArray() 与 loadShader() 会调
 * IDevice，而设备本身不是线程安全的（见 rhi.hpp），所以这两个函数只能在录制
 * 线程上调用。
 */

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "MyCraft/core.hpp"
#include "MyCraft/rhi.hpp"

namespace mc {

/**
 * 一张已经解码成 RGBA8 的图。
 *
 * 格式在这一层就定死：数组贴图要求所有层同格式同尺寸，让不同解码器各自留着
 * 原始格式只会把问题推到装配阶段。
 */
struct Image {
    std::uint32_t width = 0;      /**< 像素宽。 */
    std::uint32_t height = 0;     /**< 像素高。 */
    std::vector<std::byte> rgba;  /**< 紧密排列、行优先、自上而下。 */

    /**
     * \returns 尺寸与字节数是否自洽。
     */
    [[nodiscard]] bool valid() const noexcept {
        return width != 0 && height != 0 &&
               rgba.size() == static_cast<std::size_t>(width) * height * 4;
    }
};

/**
 * 读一张图片。
 *
 * 走 stb_image 的内存解码路径（不依赖 SDL 的图像子系统）。
 *
 * \param path 路径，相对路径按可执行文件目录解析。
 * \returns 解码后的图；失败时带错误描述。
 */
Expected<Image> loadImage(std::string_view path);

/**
 * 把若干张同尺寸的图装配成一张数组贴图。
 *
 * 尺寸不一致直接失败：自动缩放会让 UV 计算变得隐蔽，这类错误要在资产阶段炸掉。
 *
 * \param device 设备。
 * \param layers 各层图像，顺序即层号。
 * \param mip_levels 目标 mip 层数；大于 1 时在装配完成后生成整条链。
 * \param sampler 采样器参数。
 * \returns 贴图；失败时带错误描述。
 */
Expected<TextureRef> createTextureArray(IDevice& device, std::span<const Image> layers,
                                        std::uint32_t mip_levels = 1,
                                        const SamplerDesc& sampler = {});

/**
 * 按设备后端挑着色器变体。
 *
 * OpenGL 用 .gl.spv，其余用 .vk.spv；文件从资产根的 shaders/ 下取。
 *
 * \param device 设备。
 * \param backend 目标后端。
 * \param name 着色器名，不含扩展名，例如 "quad"。
 * \param stage 阶段，决定文件后缀（.vert / .frag / .comp）。
 * \returns 着色器；文件缺失或编译失败时返回无效句柄，并把原因写进日志。
 */
ShaderRef loadShader(IDevice& device, Backend backend, std::string_view name,
                     ShaderStage stage);

}  // namespace mc
