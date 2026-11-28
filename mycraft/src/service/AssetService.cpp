#include "MyCraft/service/AssetService.hpp"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3_image/SDL_image.h>
#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "MyCraft/tool/Platform.hpp"

namespace Eng::service {

namespace {

uint64_t HashPipelineState(const rhi::GraphicsPipelineState& s) noexcept {
    uint64_t h = 14695981039346656037ull;
    auto mix = [&h](uint64_t v) noexcept {
        h ^= v;
        h *= 1099511628211ull;
    };
    mix(s.depthStencil.depthTestEnable ? 1u : 0u);
    mix(s.depthStencil.depthWriteEnable ? 1u : 0u);
    mix(static_cast<uint64_t>(s.depthStencil.depthCompareOp));
    mix(s.depthStencil.stencilTestEnable ? 1u : 0u);
    mix(static_cast<uint64_t>(s.rasterizer.cullMode));
    mix(static_cast<uint64_t>(s.rasterizer.frontFace));
    mix(s.blend.blendEnable ? 1u : 0u);
    mix(static_cast<uint64_t>(s.blend.srcColorBlendFactor));
    mix(static_cast<uint64_t>(s.blend.dstColorBlendFactor));
    mix(static_cast<uint64_t>(s.blend.colorBlendOp));
    mix(static_cast<uint64_t>(s.blend.srcAlphaBlendFactor));
    mix(static_cast<uint64_t>(s.blend.dstAlphaBlendFactor));
    mix(static_cast<uint64_t>(s.blend.alphaBlendOp));
    mix(static_cast<uint64_t>(s.blend.colorWriteMask));
    return h;
}

}  // anonymous namespace

AssetService::AssetService(IRenderService* rhi) : m_rhi(rhi) {}

// ============================================================
// 纹理
// ============================================================
TexturePtr AssetService::LoadTexture(const std::string& path) {
    if (!m_rhi) {
        logError(m_logger, "[AssetService] RHI is null, cannot load texture.");
        return nullptr;
    }

    auto it = m_textureCache.find(path);
    if (it != m_textureCache.end())
        return it->second;

    auto fileData = ReadFile(path);
    if (!fileData) {
        return nullptr;
    }

    SDL_IOStream* io = SDL_IOFromConstMem(fileData->data(), fileData->size());
    if (!io) {
        logError(m_logger, "[AssetService] SDL_IOFromConstMem failed: " << SDL_GetError());
        return nullptr;
    }

    SDL_Surface* loaded = IMG_Load_IO(io, true);
    if (!loaded) {
        logError(m_logger, "[AssetService] IMG_Load_IO failed: " << path << " - " << SDL_GetError());
        return nullptr;
    }

    SDL_Surface* surf = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(loaded);
    if (!surf) {
        logError(m_logger, "[AssetService] SDL_ConvertSurface failed: " << SDL_GetError());
        return nullptr;
    }

    const size_t byteCount = static_cast<size_t>(surf->w) * surf->h * 4;
    rhi::TextureCreateInfo tci;
    tci.pixels = std::as_bytes(std::span<const uint8_t>(static_cast<const uint8_t*>(surf->pixels), byteCount));
    tci.width = surf->w;
    tci.height = surf->h;
    tci.arrayLayers = 1;  // 显式指定为 1 层的 Texture Array
    tci.requestedMips = 0;
    tci.format = rhi::TextureFormat::RGBA8_UNORM;

    tci.magFilter = rhi::FilterMode::Nearest;
    tci.minFilter = rhi::MinFilterMode::Nearest_Mipmap_Linear;
    tci.wrapU = rhi::WrapMode::ClampToEdge;
    tci.wrapV = rhi::WrapMode::ClampToEdge;
    tci.enableAnisotropy = false;

    TexturePtr tex = m_rhi->CreateTexture(tci);
    SDL_DestroySurface(surf);

    if (tex)
        m_textureCache[path] = tex;
    else
        logError(m_logger, "[AssetService] Failed to create texture: " << path);

    return tex;
}

// ============================================================
// 着色器
// ============================================================
ShaderPtr AssetService::LoadShader(const rhi::ShaderCreateInfo& info) {
    if (!m_rhi) {
        logError(m_logger, "[AssetService] RHI is null, cannot load shader.");
        return nullptr;
    }
    if (!info.IsValid()) {
        logError(m_logger, "[AssetService] ShaderCreateInfo invalid (empty module). name=" << info.debugName);
        return nullptr;
    }

    const auto effectiveState = info.pipelineState.value_or(rhi::GraphicsPipelineState{});
    const uint64_t stateHash = HashPipelineState(effectiveState);
    const uint64_t layoutHash = rhi::HashVertexLayout(info.vertexLayout);

    // 缓存键必须包含布局哈希：同一名字 + 不同顶点格式是两条不同的管线。
    const std::string cacheKey =
        std::format("{}|{}|{}|{}", info.debugName, stateHash, layoutHash, info.pushConstantSize);

    auto it = m_shaderCache.find(cacheKey);
    if (it != m_shaderCache.end())
        return it->second;

    auto shader = m_rhi->CreateShader(info);
    if (shader)
        m_shaderCache[cacheKey] = shader;
    else
        logError(m_logger, "[AssetService] Failed to load shader: " << info.debugName);
    return shader;
}

// ============================================================
// ReadFile —— SDL_IOStream 读盘去重
// ============================================================
std::shared_ptr<const std::vector<std::byte>> AssetService::ReadFile(const std::string& path) {
    // 统一拷贝一份，避免修改原字符串或引用重绑定的问题
    std::string actualPath = path;

    // 核心大招：移动端强制剥离 "assets/" 前缀
    if (Eng::tool::IsMobilePlatform()) {
        if (actualPath.rfind("assets/", 0) == 0) {
            actualPath.erase(0, 7);  // 原地擦除，比 substr 更高效，避免临时对象
        }
    }

    // 缓存检查用 actualPath，防止桌面端和安卓端串包
    if (auto it = m_fileReadCache.find(actualPath); it != m_fileReadCache.end()) {
        if (auto locked = it->second.lock())
            return locked;
    }

    // 打开文件用 actualPath
    SDL_IOStream* io = SDL_IOFromFile(actualPath.c_str(), "rb");
    if (!io) {
        logError(m_logger, "[AssetService] ReadFile: SDL_IOFromFile failed: " << path << " - " << SDL_GetError());
        m_fileReadCache.erase(path);
        return nullptr;
    }

    const Sint64 size = SDL_GetIOSize(io);
    if (size <= 0) {
        logError(m_logger,
                 "[AssetService] ReadFile: SDL_GetIOSize failed or empty: " << path << " - " << SDL_GetError());
        SDL_CloseIO(io);
        m_fileReadCache.erase(path);
        return nullptr;
    }

    auto buf = std::make_shared<std::vector<std::byte>>(static_cast<size_t>(size));
    size_t total = 0;
    const size_t expected = static_cast<size_t>(size);
    while (total < expected) {
        const size_t got = SDL_ReadIO(io, buf->data() + total, expected - total);
        if (got == 0) {
            logError(m_logger, "[AssetService] ReadFile: short read at " << total << "/" << expected << " : " << path);
            SDL_CloseIO(io);
            m_fileReadCache.erase(path);
            return nullptr;
        }
        total += got;
    }
    SDL_CloseIO(io);

    std::shared_ptr<const std::vector<std::byte>> frozen = buf;
    m_fileReadCache[path] = frozen;
    return frozen;
}

// ============================================================
// MakeShaderCreateInfo
// ============================================================
rhi::ShaderCreateInfo AssetService::MakeShaderCreateInfo(const std::string& name,
                                                         const rhi::VertexLayoutDesc& vertexLayout,
                                                         rhi::GraphicsPipelineState pipelineState,
                                                         uint32_t pushConstantSize) {
    rhi::ShaderCreateInfo info;
    info.debugName = name;
    info.vertexLayout = vertexLayout;
    info.pipelineState = pipelineState;
    info.pushConstantSize = pushConstantSize;

    if (!m_rhi) {
        logError(m_logger, "[AssetService] MakeShaderCreateInfo: RHI is null.");
        return info;
    }

    // GL 后端的 GLSL 源码里，push constant 走的是 UBO binding 2，
    // 需要 USE_OPENGL 宏来切换 entity.vert 里的声明分支。
    const auto loadGlslSource = [&](const std::string& stage) -> std::shared_ptr<const std::vector<std::byte>> {
        auto src = ReadFile("assets/shaders/src/" + name + "." + stage);
        if (!src) {
            logError(m_logger,
                     "[AssetService] MakeShaderCreateInfo: missing GLSL source '" << name << "." << stage << "'");
            return nullptr;
        }

        const std::string text(reinterpret_cast<const char*>(src->data()), src->size());
        const size_t firstNewline = text.find('\n');
        std::string injected;
        if (text.rfind("#version", 0) == 0 && firstNewline != std::string::npos) {
            injected = text.substr(0, firstNewline + 1) + "#define USE_OPENGL 1\n" + text.substr(firstNewline + 1);
        } else {
            injected = "#version 460 core\n#define USE_OPENGL 1\n" + text;
        }

        auto out = std::make_shared<std::vector<std::byte>>(injected.size());
        std::memcpy(out->data(), injected.data(), injected.size());
        return out;
    };

    const rhi::ShaderLanguage language = m_rhi->PreferredShaderLanguage();
    if (!m_rhi->SupportsShaderLanguage(language)) {
        logError(m_logger,
                 "[AssetService] MakeShaderCreateInfo: backend does not support the preferred language. name=" << name);
        return info;
    }

    switch (language) {
        case rhi::ShaderLanguage::SpirV: {
            // 两个后端都吃 SPIR-V，但产物不同：
            //   GL     → vert.gl.spv（glslc -DUSE_OPENGL --target-env=opengl4.5，Binding 装饰）
            //   Vulkan → vert.vk.spv（glslc --target-env=vulkan1.2，DescriptorSet 装饰）
            // 二者装饰不同，不能混用。
            const std::string base = "assets/shaders/build/" + name + "/";
            const bool openGLBackend = m_rhi->GetDeviceInfo().backend == "OpenGL";
            const std::string vertFile = openGLBackend ? "vert.gl.spv" : "vert.vk.spv";
            const std::string fragFile = openGLBackend ? "frag.gl.spv" : "frag.vk.spv";

            if (auto v = ReadFile(base + vertFile)) {
                info.vert = rhi::ShaderModule{rhi::ShaderLanguage::SpirV, "main", rhi::ShaderBytecode(std::move(v))};
            } else {
                logError(m_logger,
                         "[AssetService] MakeShaderCreateInfo: missing " << vertFile << " for '" << name << "'");
            }
            if (auto fr = ReadFile(base + fragFile)) {
                info.frag = rhi::ShaderModule{rhi::ShaderLanguage::SpirV, "main", rhi::ShaderBytecode(std::move(fr))};
            } else {
                logError(m_logger,
                         "[AssetService] MakeShaderCreateInfo: missing " << fragFile << " for '" << name << "'");
            }
            break;
        }
        case rhi::ShaderLanguage::Glsl: {
            if (auto v = loadGlslSource("vert")) {
                info.vert = rhi::ShaderModule{rhi::ShaderLanguage::Glsl, "main", rhi::ShaderBytecode(std::move(v))};
            }
            if (auto fr = loadGlslSource("frag")) {
                info.frag = rhi::ShaderModule{rhi::ShaderLanguage::Glsl, "main", rhi::ShaderBytecode(std::move(fr))};
            }
            break;
        }
        default:
            logError(m_logger, "[AssetService] MakeShaderCreateInfo: no asset path for language "
                                   << static_cast<int>(language) << " name=" << name);
            break;
    }

    return info;
}

}  // namespace Eng::service