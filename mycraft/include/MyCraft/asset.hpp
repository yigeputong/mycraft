#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "MyCraft/error.hpp"
#include "MyCraft/rhi.hpp"

namespace mc {

// 一张已经解码成 RGBA8 的图。
// 之所以在这一层就把格式定死：数组贴图要求所有层同格式同尺寸，
// 让不同解码器各自留着"原始格式"只会把问题推到装配阶段。
struct Image {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::byte> rgba;  // 紧密排列，行优先，自上而下

    [[nodiscard]] bool valid() const noexcept {
        return width != 0 && height != 0 &&
               rgba.size() == static_cast<std::size_t>(width) * height * 4;
    }
};

// 读一张 PNG（走 SDL_image，与引擎的平台层同底座）。
Expected<Image> loadImage(const std::string& path);

// 把若干张同尺寸的图装配成一张数组贴图。
// 尺寸不一致直接失败：自动缩放会让 UV 计算变得隐蔽，这类错误要在资产阶段炸掉。
// mip_levels > 1 时在装配完成后调用 generateMipmaps 生成整条链。
Expected<TextureRef> createTextureArray(IDevice& device, std::span<const Image> layers,
                                        std::uint32_t mip_levels = 1,
                                        const SamplerDesc& sampler = {});

// 按设备后端挑着色器变体：OpenGL 用 .gl.spv，其余用 .vk.spv。
// 找不到文件时返回无效句柄，并把"缺的是哪个文件"写进日志。
ShaderRef loadShader(IDevice& device, Backend backend, const std::string& name,
                     ShaderStage stage);

}  // namespace mc
