/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryTerrainView
 *
 * 地形渲染：把 `TerrainWorld` 里的区块变成 GPU 网格，并按帧提交 packet。
 *
 * 之所以不做成引擎模块：地形是**游戏的**概念（区块尺寸、方块图集、面剔除
 * 规则都属于 Mycraft），引擎只提供 RHI 与场景层。这个类因此只依赖 `mc`。
 */

#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include <MyCraft/data.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>

#include "game/world/ChunkMesher.h"

namespace game::world {

class TerrainWorld;

/**
 * 一片地形的渲染侧：图集、管线、每区块的网格，以及它们的深度目标。
 *
 * 生命周期：`initialize()` 之后才能用；`shutdown()` 或析构必须在设备销毁**之前**。
 */
class TerrainView {
public:
    TerrainView() = default;
    ~TerrainView();

    TerrainView(const TerrainView&) = delete;
    TerrainView& operator=(const TerrainView&) = delete;
    TerrainView(TerrainView&&) = delete;
    TerrainView& operator=(TerrainView&&) = delete;

    /**
     * 建图集与管线。不生成任何区块——区块由 `TerrainWorld` 负责。
     *
     * \param device 设备。
     * \param data 方块与物品数据。
     * \returns 是否成功；失败时已经把原因写进日志。
     */
    bool initialize(mc::IDevice& device, const mc::GameData& data);

    /**
     * 让 GPU 侧的网格跟上世界的区块表。
     *
     * 新出现的区块会网格化并上传；已经不在世界里的区块会释放。每帧调用一次
     * 是安全的（没有变化时什么也不做）。
     *
     * \param device 设备。
     * \param world 区块数据。
     */
    void sync(mc::IDevice& device, const TerrainWorld& world);

    /**
     * 取世界 pass 的深度目标，尺寸变化时自动重建。
     *
     * \param device 设备。
     * \param width 目标宽（像素）。
     * \param height 目标高（像素）。
     * \returns 深度贴图句柄；失败返回空句柄（此时地形会画在无深度的目标上）。
     */
    [[nodiscard]] mc::TextureHandle depthTarget(mc::IDevice& device, std::uint32_t width, std::uint32_t height);

    /**
     * 往 pass 里追加所有区块的 packet。
     *
     * \param pass 目标 pass（必须是带深度的世界 pass）。
     * \param view_projection 视图投影矩阵，64 字节 push constant。
     */
    void addPackets(mc::RenderPass& pass, const glm::mat4& view_projection) const;

    /** \returns 是否初始化成功。 */
    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    /** \returns 已上传的区块数。 */
    [[nodiscard]] std::size_t chunkCount() const noexcept { return m_chunks.size(); }

    /** \returns 已上传的顶点总数。 */
    [[nodiscard]] std::size_t vertexCount() const noexcept { return m_vertex_total; }

    /** 释放全部 GPU 资源。可重复调用。 */
    void shutdown();

private:
    /** 一块区块在 GPU 上的部分。 */
    struct ChunkGpu {
        mc::BufferRef vertex_buffer{};
        mc::BufferRef index_buffer{};
        std::uint32_t index_count = 0;
        std::uint32_t vertex_count = 0;
        // 十字精灵单独一套：不透明管线会按背面剔除，精灵两个面都要看得见。
        mc::BufferRef sprite_vertex_buffer{};
        mc::BufferRef sprite_index_buffer{};
        std::uint32_t sprite_index_count = 0;
        std::uint32_t sprite_vertex_count = 0;
        // 液体再一套：半透明、不剔除，而且水面比方块顶面低一点。
        mc::BufferRef water_vertex_buffer{};
        mc::BufferRef water_index_buffer{};
        std::uint32_t water_index_count = 0;
        std::uint32_t water_vertex_count = 0;
        glm::vec3 bounds_min{0.0F};
        glm::vec3 bounds_max{0.0F};
    };

    mc::IDevice* m_device = nullptr;
    mc::TextureRef m_atlas{};
    mc::PipelineRef m_pipeline{};
    mc::PipelineRef m_sprite_pipeline{};
    mc::PipelineRef m_water_pipeline{};
    mc::ShaderRef m_vertex_shader{};
    mc::ShaderRef m_fragment_shader{};
    mc::TextureRef m_depth{};
    std::unique_ptr<LayerTable> m_layers;
    std::unordered_map<std::uint64_t, ChunkGpu> m_chunks;
    std::uint32_t m_depth_width = 0;
    std::uint32_t m_depth_height = 0;
    std::size_t m_vertex_total = 0;
    bool m_ready = false;
};

}  // namespace game::world
