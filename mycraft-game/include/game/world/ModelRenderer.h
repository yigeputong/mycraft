/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include <MyCraft/gltf.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>

namespace game::world {

/**
 * 把 glTF 模型摆进世界。
 *
 * 每个 primitive 一对顶点/索引缓冲；材质贴图各一张；节点世界矩阵在加载时
 * 算好，摆放时再乘实例矩阵。动画版本由调用方传入 `sampleAnimation()` 的
 * 节点局部矩阵，逐帧按父链合成。
 *
 * 顶点复用 `TerrainVertex`（56 字节，location 0..5），所以模型管线可以和
 * 地形共用布局，只是着色器不同：模型采样材质贴图，不走方块图集。
 */
class ModelRenderer {
public:
    /**
     * 编译模型管线并上传所有 primitive。
     *
     * \param texture_path 材质没有内嵌贴图时使用的图片；为空则用纯白 1x1。
     */
    bool initialize(mc::IDevice& device, const mc::GltfModel& model, const std::string& texture_path);

    /**
     * 按实例摆放，把绘制包追加到 pass。同一个模型的多个实例共用缓冲。
     *
     * \param tint 整体着色乘数；受击闪红时传 (1.8,0.5,0.5)，正常为白色。
     */
    void addInstances(mc::RenderPass& pass,
                      const glm::mat4& view_projection,
                      std::span<const glm::mat4> transforms,
                      glm::vec4 tint = glm::vec4(1.0F)) const;

    /**
     * 动画版本：node_locals 是 sampleAnimation() 算出的每个节点局部矩阵，
     * 这里按父链合成世界矩阵再摆实例。尺寸必须等于模型节点数。
     */
    void addAnimatedInstances(mc::RenderPass& pass,
                              const glm::mat4& view_projection,
                              std::span<const glm::mat4> transforms,
                              std::span<const glm::mat4> node_locals,
                              glm::vec4 tint = glm::vec4(1.0F)) const;

    /** \returns 管线与缓冲是否已就绪。 */
    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    /** 释放 GPU 资源。 */
    void shutdown();

private:
    struct PrimitiveGpu {
        mc::BufferRef vertex_buffer;
        mc::BufferRef index_buffer;
        mc::TextureHandle texture{};
        std::uint32_t index_count = 0;
        glm::mat4 node_world{1.0F};
        int node = -1;  // 所属节点，动画时用它查逐帧世界矩阵
    };

    mc::ShaderRef m_vertex_shader;
    mc::ShaderRef m_fragment_shader;
    mc::PipelineRef m_pipeline;
    mc::TextureRef m_default_texture;
    std::vector<mc::TextureRef> m_textures;
    std::vector<PrimitiveGpu> m_primitives;
    std::vector<int> m_node_parent;
    std::vector<int> m_node_order;  // 父节点在前，逐帧合成世界矩阵用
    mutable std::vector<glm::mat4> m_node_worlds;
    bool m_ready = false;
};

}  // namespace game::world
