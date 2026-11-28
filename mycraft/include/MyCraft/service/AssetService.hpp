#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "MyCraft/service/IRenderService.hpp"
#include "MyCraft/tool/Log.hpp"

namespace Eng::service {

class AssetService {
public:
    explicit AssetService(IRenderService* rhi);
    ~AssetService() = default;

    AssetService(const AssetService&) = delete;
    AssetService& operator=(const AssetService&) = delete;

    // ==================== 原始文件读取 ====================
    /**
     * @brief 读取任意二进制文件到只读字节数组。
     * @details 内部用 weak_ptr 做"读盘去重"：同一路径并发/连续调用时，
     *          只要外部仍持有上一次返回的 shared_ptr，就不会重新读盘。
     *          外部全部释放后，缓存项自动过期（弱引用失效）。
     * @return 空文件 / 打不开返回 nullptr。
     */
    std::shared_ptr<const std::vector<std::byte>> ReadFile(const std::string& path);

    // ==================== 纹理 ====================
    TexturePtr LoadTexture(const std::string& path);

    // ==================== 着色器 ====================
    ShaderPtr LoadShader(const rhi::ShaderCreateInfo& info);

    /**
     * @brief 根据着色器名与后端偏好的语言，填充 ShaderCreateInfo。
     * @details 内部流程：
     *          1. 问一次 `m_rhi->PreferredShaderLanguage()` 决定取哪种产物
     *             - SpirV：按后端取 assets/shaders/build/<name>/vert.gl.spv 或 vert.vk.spv
     *             - Glsl ：读 assets/shaders/src/<name>.vert（源码，运行期文本编译），
     *                      并在 #version 之后注入 `#define USE_OPENGL 1`
     *          2. 调 ReadFile 读入（带 weak_ptr 去重）
     *          3. vertexLayout / pipelineState / pushConstantSize 原样透传
     * @param vertexLayout 顶点布局。空布局表示该管线不读顶点输入。
     * @return 完整可用的 ShaderCreateInfo。读取失败时对应模块为 Empty()，
     *         IsValid() 会返回 false。
     */
    rhi::ShaderCreateInfo MakeShaderCreateInfo(const std::string& name, const rhi::VertexLayoutDesc& vertexLayout,
                                               rhi::GraphicsPipelineState pipelineState = {},
                                               uint32_t pushConstantSize = 0);

private:
    IRenderService* m_rhi = nullptr;
    std::unique_ptr<tool::Log> m_logger = std::make_unique<tool::Log>();

    std::unordered_map<std::string, TexturePtr> m_textureCache;
    std::unordered_map<std::string, ShaderPtr> m_shaderCache;

    // ★ 文件读取去重缓存：weak_ptr 让外部持有者决定生命周期
    std::unordered_map<std::string, std::weak_ptr<const std::vector<std::byte>>> m_fileReadCache;
};

}  // namespace Eng::service