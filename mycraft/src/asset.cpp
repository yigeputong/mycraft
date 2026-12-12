#include "MyCraft/asset.hpp"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_pixels.h>
#include <SDL3/SDL_surface.h>
#include <SDL3_image/SDL_image.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "MyCraft/core.hpp"
#include "MyCraft/platform.hpp"
#include "MyCraft/rhi.hpp"

namespace mc {
namespace {

const Logger& assetLog() {
    // static：Logger 现在是"值对象"（string_view + 枚举），返回引用就必须让它活
    // 得比调用者久。少了 static 会返回悬垂引用——能编过，但那是未定义行为。
    static const Logger logger{"asset"};
    return logger;
}

const char* stageSuffix(ShaderStage stage) {
    switch (stage) {
        case ShaderStage::Vertex: return ".vert";
        case ShaderStage::Fragment: return ".frag";
        case ShaderStage::Compute: return ".comp";
    }
    return ".vert";
}

}  // namespace

Expected<Image> loadImage(std::string_view path) {
    const std::string path_string{path};
    const std::string resolved = resolvePath(path);
    const auto bytes = readFileBytes(resolved);
    if (!bytes.has_value()) {
        return failAs<Image>(bytes.error().message);
    }

    SDL_IOStream* stream = SDL_IOFromConstMem(bytes->data(), bytes->size());
    if (stream == nullptr) {
        return failAs<Image>("SDL_IOFromConstMem failed: " + std::string(SDL_GetError()));
    }

    SDL_Surface* loaded = IMG_Load_IO(stream, true);
    if (loaded == nullptr) {
        return failAs<Image>("decode failed: " + std::string(SDL_GetError()) + " (" + resolved + ")");
    }

    SDL_Surface* converted = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_ABGR8888);
    SDL_DestroySurface(loaded);
    if (converted == nullptr) {
        return failAs<Image>("pixel format conversion failed: " + std::string(SDL_GetError()));
    }

    Image image{};
    image.width = static_cast<std::uint32_t>(converted->w);
    image.height = static_cast<std::uint32_t>(converted->h);
    image.rgba.resize(static_cast<std::size_t>(image.width) * image.height * 4);

    const auto* source = static_cast<const std::byte*>(converted->pixels);
    const std::size_t row_bytes = static_cast<std::size_t>(image.width) * 4;
    for (std::uint32_t row = 0; row < image.height; ++row) {
        const std::byte* src_row = source + (static_cast<std::ptrdiff_t>(row) * converted->pitch);
        // 不翻转：图像格式的首行就是"视觉上的顶行"，而引擎约定"贴图第 0 行 = 画面上边"
        // （裁剪空间 Y 向下，与 D3D/Vulkan 一致）。两者顺序本来就相同。
        std::byte* dst_row = image.rgba.data() + (static_cast<std::ptrdiff_t>(row) * row_bytes);
        std::copy(src_row, src_row + row_bytes, dst_row);
    }
    SDL_DestroySurface(converted);

    if (!image.valid()) {
        return failAs<Image>("decoded image is empty: " + resolved);
    }
    return image;
}

Expected<TextureRef> createTextureArray(IDevice& device, std::span<const Image> layers,
                                        std::uint32_t mip_levels, const SamplerDesc& sampler) {
    if (layers.empty()) {
        return failAs<TextureRef>("createTextureArray: 没有任何图层");
    }
    const std::uint32_t width = layers.front().width;
    const std::uint32_t height = layers.front().height;
    for (std::size_t i = 0; i < layers.size(); ++i) {
        if (!layers[i].valid()) {
            return failAs<TextureRef>("createTextureArray: 第 " + std::to_string(i) + " 层不是有效图像");
        }
        if (layers[i].width != width || layers[i].height != height) {
            // 尺寸不一致是资产错误，不是运行时问题：明确报出第几层、差多少。
            return failAs<TextureRef>("createTextureArray: 第 " + std::to_string(i) + " 层尺寸 " +
                        std::to_string(layers[i].width) + "x" + std::to_string(layers[i].height) +
                        " 与第 0 层的 " + std::to_string(width) + "x" + std::to_string(height) +
                        " 不一致");
        }
    }

    TextureDesc desc{};
    desc.width = width;
    desc.height = height;
    desc.array_layers = static_cast<std::uint32_t>(layers.size());
    desc.mip_levels = mip_levels;
    desc.format = TextureFormat::RGBA8_UNorm;
    desc.usage = TextureUsage::Sampled;
    desc.sampler = sampler;
    desc.debug_name = "texture-array";

    TextureRef texture = device.createTexture(desc);
    if (!texture.valid()) {
        return failAs<TextureRef>("createTextureArray: 创建数组贴图失败");
    }

    for (std::uint32_t layer = 0; layer < desc.array_layers; ++layer) {
        device.updateTexture(texture.handle(), layer, 0, std::span<const std::byte>(layers[layer].rgba));
    }
    if (mip_levels > 1) {
        device.generateMipmaps(texture.handle());
    }
    return texture;
}

ShaderRef loadShader(IDevice& device, Backend backend, std::string_view name,
                     ShaderStage stage) {
    const std::string name_string{name};
    // Vulkan 吃 SPIR-V；OpenGL 走 SPIRV-Cross 转出来的 GLSL 文本——GL 的 SPIR-V 路径
    // 对"独立纹理 + 独立采样器"支持不好，转成 GLSL 才会合成一个 sampler2DArray。
    // 迁移期里还没换成 HLSL 的着色器只有 .gl.spv，所以 GL 侧保留 SPIR-V 兜底。
    if (backend == Backend::OpenGL) {
        const std::string text_file = "shaders/" + name_string + stageSuffix(stage) + ".gl.glsl";
        const auto text = readFileBytes(assetPath(text_file));
        if (text.has_value()) {
            ShaderDesc desc{};
            desc.stage = stage;
            desc.language = ShaderLanguage::Glsl;
            desc.bytecode = std::span<const std::byte>(text->data(), text->size());
            desc.debug_name = name_string + stageSuffix(stage);
            return device.createShader(desc);
        }
    }

    const std::string suffix = (backend == Backend::OpenGL) ? ".gl.spv" : ".vk.spv";
    const std::string file = "shaders/" + name_string + stageSuffix(stage) + suffix;

    const auto bytes = readFileBytes(assetPath(file));
    if (!bytes.has_value()) {
        assetLog().error("缺少着色器变体 {}：{}", file, errorText(bytes.error()));
        return ShaderRef{};
    }

    ShaderDesc desc{};
    desc.stage = stage;
    desc.language = ShaderLanguage::SpirV;
    desc.bytecode = std::span<const std::byte>(bytes->data(), bytes->size());
    desc.debug_name = name_string + stageSuffix(stage);
    return device.createShader(desc);
}

}  // namespace mc
