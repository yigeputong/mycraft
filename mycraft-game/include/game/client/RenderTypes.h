#pragma once

// ============================================================
// 业务层渲染数据类型
//
// RHI 只认「字节 + 步长 + 属性描述」，不认识任何具体顶点字段。
// 这里定义的 TerrainVertex / EntityInstanceData 就是业务层的顶点与
// push constant 格式，布局必须与 assets/shaders/src 下的着色器输入一致。
// ============================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <glm/glm.hpp>
#include <span>
#include <type_traits>
#include <vector>

#include "MyCraft/service/IRenderService.hpp"


namespace game::client {

namespace rhi = Eng::service::rhi;

/**
 * @brief 地形 / 水面 / 实体模型 / 天空盒共用的顶点格式。
 *
 * 与 mesh.vert、water.vert、entity.vert、lod.vert、sky.vert 的输入一致：
 * 位置、法线、UV、图集层号、AO 系数、光照信息。
 *
 * @note 字段顺序即内存顺序，改字段必须同步改 MakeTerrainVertexLayout()。
 */
struct TerrainVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
    float layer;      ///< 纹理数组层号。
    float ao;         ///< AO 系数（1.0 = 不受遮蔽）。
    glm::vec4 light;  ///< 光照信息（x=天空光, y=方块光, ...）。
};

/// 顶点属性表：location 与着色器 `layout(location = N)` 一一对应。
inline constexpr std::array<rhi::VertexAttribute, 6> kTerrainVertexAttributes{{
    {0, rhi::VertexFormat::Vec3, static_cast<uint32_t>(offsetof(TerrainVertex, position))},
    {1, rhi::VertexFormat::Vec3, static_cast<uint32_t>(offsetof(TerrainVertex, normal))},
    {2, rhi::VertexFormat::Vec2, static_cast<uint32_t>(offsetof(TerrainVertex, uv))},
    {3, rhi::VertexFormat::Float, static_cast<uint32_t>(offsetof(TerrainVertex, layer))},
    {4, rhi::VertexFormat::Float, static_cast<uint32_t>(offsetof(TerrainVertex, ao))},
    {5, rhi::VertexFormat::Vec4, static_cast<uint32_t>(offsetof(TerrainVertex, light))},
}};

/// 构造 RHI 需要的顶点布局描述（启动期调用，次数极少，允许一次分配）。
[[nodiscard]] inline rhi::VertexLayoutDesc MakeTerrainVertexLayout() {
    rhi::VertexLayoutDesc layout;
    layout.attributes.assign(kTerrainVertexAttributes.begin(), kTerrainVertexAttributes.end());
    layout.stride = static_cast<uint32_t>(sizeof(TerrainVertex));
    return layout;
}

/// RHI 只搬运字节，不做构造/析构，所以顶点必须是可平凡拷贝的。
static_assert(std::is_trivially_copyable_v<TerrainVertex>,
              "TerrainVertex must be trivially copyable: the RHI only moves raw bytes");

/**
 * @brief 实体类绘制的每对象参数，对应着色器里 `push_constant` 的 PerObject。
 *
 * 布局必须与 entity.vert 的 `PerObject` 一致：
 * `mat4 model; vec4 tintColor; vec4 uvOffsetScale;`
 */
struct EntityInstanceData {
    glm::mat4 model{1.0f};                            ///< 模型矩阵。
    glm::vec4 tintColor{1.0f, 1.0f, 1.0f, 1.0f};      ///< 颜色乘子，默认白色。
    glm::vec4 uvOffsetScale{0.0f, 0.0f, 1.0f, 1.0f};  ///< UV 偏移 + 缩放，默认不变换。
};

static_assert(std::is_trivially_copyable_v<EntityInstanceData>,
              "EntityInstanceData must be trivially copyable: it is passed to RHI as bytes");
static_assert(sizeof(EntityInstanceData) == 96,
              "EntityInstanceData must match the shader's PerObject block (mat4 + vec4 + vec4)");
static_assert(sizeof(EntityInstanceData) <= 128, "EntityInstanceData exceeds the 128-byte push constant limit");

static_assert(sizeof(TerrainVertex) == 56,
              "TerrainVertex layout changed: update MakeTerrainVertexLayout() and the shader inputs together");

// ------------------------------------------------------------
// 提交辅助：RHI 只吃字节，这里把业务结构体转成字节跨度。
// ------------------------------------------------------------

/// 把一份 EntityInstanceData 转成 push constant 的字节跨度。
/// @warning 返回的跨度指向 data 内部，data 必须活得比这次 Draw 更久。
[[nodiscard]] inline std::span<const std::byte> AsBytes(const EntityInstanceData& data) noexcept {
    return std::as_bytes(std::span<const EntityInstanceData>(&data, 1));
}

/// 把顶点数组转成裸字节，交给 SceneRenderer 的字节接口。
[[nodiscard]] inline std::vector<std::byte> ToVertexBytes(const std::vector<TerrainVertex>& vertices) {
    std::vector<std::byte> bytes(vertices.size() * sizeof(TerrainVertex));
    if (!bytes.empty()) {
        std::memcpy(bytes.data(), vertices.data(), bytes.size());
    }
    return bytes;
}

// ------------------------------------------------------------
// 管线状态预设（原来住在 rhi::GraphicsPipelineState::Preset* 里，现在归业务）
// ------------------------------------------------------------

/// 不透明几何体：深度测试 + 写入，背面剔除，不混合。
[[nodiscard]] constexpr rhi::GraphicsPipelineState OpaquePipeline() {
    return rhi::GraphicsPipelineState{};
}

/// 半透明几何体（水）：深度测试开、深度写入关、标准 alpha 混合。
[[nodiscard]] constexpr rhi::GraphicsPipelineState TransparentPipeline() {
    rhi::GraphicsPipelineState state;
    state.depthStencil.depthWriteEnable = false;
    state.blend.blendEnable = true;
    return state;
}

/// 天空盒：内表面可见（不剔除），深度测试 LessOrEqual，不写深度。
[[nodiscard]] constexpr rhi::GraphicsPipelineState SkyboxPipeline() {
    rhi::GraphicsPipelineState state;
    state.rasterizer.cullMode = rhi::CullMode::None;
    state.depthStencil.depthWriteEnable = false;
    return state;
}

/// 手部模型：永远画在最上层，不做深度测试，也不写深度。
[[nodiscard]] constexpr rhi::GraphicsPipelineState HandPipeline() {
    rhi::GraphicsPipelineState state;
    state.depthStencil.depthTestEnable = false;
    state.depthStencil.depthWriteEnable = false;
    return state;
}

}  // namespace game::client