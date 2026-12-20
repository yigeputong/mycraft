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

#include <MyCraft/asset.hpp>
#include <MyCraft/data.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "game/world/ChunkMesher.h"

namespace mg::world {

class TerrainWorld;

/**
 * 视距裁剪：只提交中心区块附近的那一圈。
 *
 * 数据层（`TerrainWorld`）保留的区块比画出来的多——玩家走到可视边缘时脚下
 * 还得有地面。两者分开之后，"备多远"和"画多远"各自独立。
 *
 * 距离按切比雪夫（方形）算：区块是方的，方形裁剪和流式加载的方形区域能够
 * 对上，不会在角落留下不该看见的洞。
 */
struct ViewCull {
    int center_chunk_x = 0;
    int center_chunk_z = 0;
    // 半径（区块）。负数表示不裁剪，提交全部已加载区块。
    int radius_chunks = -1;
};

/**
 * 地形渲染的画质设置：图集采样与 AO 强度。
 *
 * 这三项只影响"怎么采样/怎么压暗"，不影响网格数据；所以改它们不需要重新
 * 网格化，只重建图集纹理即可。
 */
struct TerrainViewSettings {
    std::uint32_t mipmap_levels = 1; /**< 图集 mip 级数；1 表示不生成。 */
    float anisotropy = 1.0F;         /**< 各向异性倍数；1 表示关闭。 */
    float ao_strength = 1.0F;        /**< 顶点 AO 强度，0 = 不压暗，1 = 全强度。 */
};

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
     * \param settings 图集采样与 AO 强度（mipmap/各向异性/AO）。
     * \returns 是否成功；失败时已经把原因写进日志。
     */
    bool initialize(mc::IDevice& device, const mc::GameData& data, const TerrainViewSettings& settings = {});

    /**
     * 只换采样参数（mip 级数 / 各向异性），重建图集纹理。
     *
     * 网格里的层号与顶点都不变，所以不重新网格化；旧图集在调用前必须没有
     * 正在录制的帧引用它（调用点在两帧之间）。
     *
     * \param device 设备。
     * \param mipmap_levels mip 级数（1 表示不生成）。
     * \param anisotropy 各向异性倍数（1 表示关闭）。
     * \returns 是否成功。
     */
    bool setAtlasSampling(mc::IDevice& device, std::uint32_t mipmap_levels, float anisotropy);

    /**
     * 改 AO 强度；下一帧起生效（走 push constant，不改网格）。
     *
     * \param strength 0..1，超出会被夹取。
     */
    void setAoStrength(float strength) noexcept;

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
     * 往 pass 里追加区块的 packet；`cull` 之外的不提交。
     *
     * \param pass 目标 pass（必须是带深度的世界 pass）。
     * \param view_projection 视图投影矩阵（80 字节 push constant 的前 64 字节）。
     * \param animation_time_seconds 动画秒数，水面片元用它在 UV 上做波纹；
     *        同一个值重放能得到同一相位，截图复现时用它。
     * \param cull 视距裁剪。网格仍然保持全量缓存，只有提交这一步按距离筛。
     */
    void addPackets(mc::RenderPass& pass, const glm::mat4& view_projection, float animation_time_seconds,
                    const ViewCull& cull, const glm::vec3& camera_position, float daylight) const;

    /**
     * 一帧里要画的小方块（掉落物）。
     *
     * 复用不透明地形管线与图集：立方体用的是地形顶点格式，只是层号来自物品。
     * 不另起管线是刻意的——掉落物数量少，多一条管线只会多一份 shader 与状态。
     */
    struct ItemBox {
        glm::mat4 transform{1.0F};               /**< 单位立方体（±0.5）的模型矩阵。 */
        int layer = 0;                           /**< 图集层号。 */
        glm::vec4 light{1.0F, 0.0F, 0.0F, 0.0F}; /**< (天光, 方块光, 0, 0)，0..15。 */
    };

    /**
     * 追加上一帧的全部小方块；没有方块时什么也不做。
     *
     * \param pass 世界 pass。
     * \param view_projection 视图投影矩阵。
     * \param animation_time_seconds 水面动画时间（同一份 push constant）。
     * \param boxes 小方块列表（数量少，逐帧重建顶点缓冲）。
     */
    void addItemBoxes(mc::RenderPass& pass, const glm::mat4& view_projection, float animation_time_seconds,
                      std::span<const ItemBox> boxes);

    /** \returns 是否初始化成功。 */
    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    /** \returns 已上传的区块数。 */
    [[nodiscard]] std::size_t chunkCount() const noexcept { return m_chunks.size(); }

    /** \returns 上一次 `addPackets` 通过裁剪、实际提交的区块数。 */
    [[nodiscard]] std::size_t visibleChunkCount() const noexcept { return m_visible_chunks; }

    /// 方块图集（TerrainView 拥有；LOD 走同一套 Texture2DArray，借它采样）。
    [[nodiscard]] mc::TextureHandle atlasTexture() const noexcept {
        return m_atlas.valid() ? m_atlas.handle() : mc::TextureHandle{};
    }

    /** \returns 已上传的顶点总数。 */
    [[nodiscard]] std::size_t vertexCount() const noexcept { return m_vertex_total; }

    /**
     * \param tile 贴图名（`BlockFaceTex::tile`，不带路径与扩展名）。
     * \returns 图集层号；未初始化或名字不存在返回 -1。
     */
    [[nodiscard]] int tileLayer(const std::string& tile) const;

    /**
     * tint 名字 → RGB 系数（0..255）。
     *
     * 图集在 `initialize()` 里按这个系数乘像素；客户端画 HUD 物品图标时也要用
     * 同一套系数，否则草方块/树叶这类灰阶贴图会显示成白色。
     */
    [[nodiscard]] static glm::vec3 tintFactor(std::string_view tint);

    /**
     * 丢弃全部已上传的网格，保留管线与图集。
     *
     * 换世界时用：区块键只由坐标决定，新世界的网格必须整批重建，不能按旧键复用。
     * 调用时不能有帧正在录制——释放的是上一帧命令可能仍在引用的顶点缓冲。
     */
    void clearChunks();

    /** 释放全部 GPU 资源。可重复调用。 */
    void shutdown();

private:
    /** 用缓存的图集像素重建纹理（改 mipmap/各向异性时用）。 */
    bool rebuildAtlas(mc::IDevice& device, std::uint32_t mipmap_levels, float anisotropy);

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
    // 图集原始像素留一份：改 mipmap/各向异性时只重建纹理，不用重新解码贴图。
    std::vector<mc::Image> m_atlas_images;
    std::uint32_t m_atlas_mip_levels = 1;
    float m_atlas_anisotropy = 1.0F;
    float m_ao_strength = 1.0F;
    mc::PipelineRef m_pipeline{};
    mc::PipelineRef m_sprite_pipeline{};
    mc::PipelineRef m_water_pipeline{};
    mc::ShaderRef m_vertex_shader{};
    mc::ShaderRef m_fragment_shader{};
    mc::TextureRef m_depth{};
    std::unique_ptr<LayerTable> m_layers;
    std::unordered_map<std::uint64_t, ChunkGpu> m_chunks;
    // 掉落物用的动态缓冲：容量按需翻倍，不随区块生命周期走。
    mc::BufferRef m_item_vertex_buffer{};
    mc::BufferRef m_item_index_buffer{};
    std::uint32_t m_item_capacity_vertices = 0;
    std::uint32_t m_item_capacity_indices = 0;
    std::uint32_t m_depth_width = 0;
    std::uint32_t m_depth_height = 0;
    std::size_t m_vertex_total = 0;
    // addPackets 是 const 的（只读网格、只往 pass 里追加），但统计可见区块数
    // 需要写一次状态；mutable 比把整个方法改成非 const 更贴近实际语义。
    mutable std::size_t m_visible_chunks = 0;
    bool m_ready = false;
};

}  // namespace mg::world
