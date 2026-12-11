// 天空渲染器：在 world pass 之前画一张覆盖整屏的天穹。
//
// 顺序很重要：天空 pass 负责清颜色，world pass 只清深度。这样世界几何永远盖在
// 天空上，而玩家抬头时看到的是天而不是清屏色。

#pragma once

#include <cstdint>

#include <glm/glm.hpp>

#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>

namespace game::world {

/**
 * 天空渲染器。
 *
 * 用一个全屏三角形（3 顶点 + 3 索引）配合相机逆矩阵逐像素反投影视线，颜色公式
 * 与旧客户端 sky.frag 一致。无深度、不剔除、不混合。
 */
class SkyRenderer {
public:
    SkyRenderer() = default;
    ~SkyRenderer();

    SkyRenderer(const SkyRenderer&) = delete;
    SkyRenderer& operator=(const SkyRenderer&) = delete;
    SkyRenderer(SkyRenderer&&) = delete;
    SkyRenderer& operator=(SkyRenderer&&) = delete;

    /**
     * 创建着色器、管线和全屏三角形缓冲。
     * \returns 失败时返回 false，调用方可以当作"没有天空"继续跑。
     */
    bool initialize(mc::IDevice& device);

    /**
     * 往场景里追加一个 "sky" pass；必须在本帧 world pass 之前调用。
     * \param depth_target 与 world pass 共用的深度目标，天空 pass 用它把深度清成 1；
     *        不传则世界 pass 自己负责清深度（此时调用方应给 world pass 设清屏色）。
     */
    void addPass(mc::SceneFrame& frame, const glm::mat4& view, const glm::mat4& projection, float time_of_day,
                 const glm::vec3& camera, mc::TextureHandle depth_target = {});

    /** \returns 管线是否就绪（未就绪时 addPass 是空操作）。 */
    [[nodiscard]] bool ready() const noexcept { return m_pipeline.valid(); }

    /** 释放 GPU 资源。 */
    void shutdown();

private:
    // 与 sky.frag.hlsl 的 SkyConstantsData 布局一致，两套后端的 80 字节约定也一致。
    struct PushConstants {
        glm::mat4 inv_view_projection = glm::mat4(1.0F);
        glm::vec4 time_and_camera = glm::vec4(0.0F);
    };
    static_assert(sizeof(PushConstants) == 80, "天空 push constant 必须是 80 字节");

    mc::IDevice* m_device = nullptr;
    mc::ShaderRef m_vertex_shader;
    mc::ShaderRef m_fragment_shader;
    mc::PipelineRef m_pipeline;
    mc::BufferRef m_vertex_buffer;
    mc::BufferRef m_index_buffer;
};

}  // namespace game::world
