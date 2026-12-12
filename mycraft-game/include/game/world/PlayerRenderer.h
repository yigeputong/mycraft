/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryPlayerRenderer
 *
 * 远端玩家的渲染：玩家皮肤盒体 + 模型管线。
 *
 * 与 `ItemRenderer`/`ModelRenderer` 的分工：本类只画"玩家"这一种网格，顶点
 * 在初始化时上传一次，之后每个远端玩家一个 packet（128 字节 push = 视角 *
 * 模型矩阵）。
 */

#pragma once

#include "game/net/Protocol.h"
#include "game/world/PlayerMesh.h"
#include "game/world/TerrainVertex.h"

#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace game::world {

class PlayerRenderer {
public:
    PlayerRenderer() noexcept = default;
    ~PlayerRenderer() = default;

    PlayerRenderer(const PlayerRenderer&) = delete;
    PlayerRenderer& operator=(const PlayerRenderer&) = delete;

    /**
     * 加载皮肤、创建管线与常驻缓冲。
     *
     * \param texture_path 皮肤 PNG（`assets/textures/entity/player.png`）。
     */
    bool initialize(mc::IDevice& device, const std::string& texture_path);

    void shutdown();

    [[nodiscard]] bool ready() const noexcept { return m_pipeline.valid(); }

    /**
     * 把一批远端玩家追加进渲染 pass。
     *
     * \param view_projection 本帧相机矩阵。
     * \param players 远端玩家状态（脚底中心）。
     * \param local_id 本地玩家 id，与它相同的条目跳过（自己不应该画在自己脸上）。
     */
    void addPlayers(mc::RenderPass& pass, const glm::mat4& view_projection,
                    std::span<const game::net::RemotePlayerState> players, std::uint16_t local_id);

private:
    mc::PipelineRef m_pipeline;
    mc::ShaderRef m_vertex_shader;
    mc::ShaderRef m_fragment_shader;
    mc::TextureRef m_skin;
    mc::BufferRef m_vertex_buffer;
    mc::BufferRef m_index_buffer;
    std::uint32_t m_vertex_count = 0U;
    std::uint32_t m_index_count = 0U;
};

}  // namespace game::world
