#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

#include "MyCraft/service/AssetService.hpp"
#include "MyCraft/service/IRenderService.hpp"
#include "MyCraft/tool/Log.hpp"
#include "MyCraft/tool/RAIIThread.hpp"

namespace Eng::client {

// ★ 引擎层统一的视锥体，修复了 [0,1] 深度范围的提取
struct Frustum {
    glm::vec4 planes[6];

    void UpdatePlanes(const glm::mat4& vp) {
        auto row = [&](int r) { return glm::vec4(vp[0][r], vp[1][r], vp[2][r], vp[3][r]); };
        glm::vec4 r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);

        planes[0] = r3 + r0;  // Left
        planes[1] = r3 - r0;  // Right
        planes[2] = r3 + r1;  // Bottom
        planes[3] = r3 - r1;  // Top
        planes[4] = r2;       // Near (因为 Z ∈ [0,1]，所以是 r2 而不是 r3 + r2)
        planes[5] = r3 - r2;  // Far

        for (auto& p : planes) {
            float len = glm::length(glm::vec3(p));
            if (len > 0.0f)
                p /= len;
        }
    }

    bool TestAABB(const glm::vec3& mn, const glm::vec3& mx) const {
        for (int i = 0; i < 6; ++i) {
            const auto& p = planes[i];
            glm::vec3 n(p);
            float d = p.w;
            glm::vec3 v(n.x >= 0 ? mx.x : mn.x, n.y >= 0 ? mx.y : mn.y, n.z >= 0 ? mx.z : mn.z);
            if (glm::dot(n, v) + d < 0.0f)
                return false;
        }
        return true;
    }
};

// ★ 纯数据 Buffer 组合
struct RenderMesh {
    service::BufferPtr vbo;
    service::BufferPtr ibo;
    uint32_t indexCount = 0;
    uint32_t vertexCount = 0;
    bool indexed = false;
};

/**
 * @brief 渲染大脑：只管批处理、剔除与提交，不认识任何具体顶点类型。
 *
 * 顶点以裸字节提交，步长来自构造时传入的 @ref service::rhi::VertexLayoutDesc。
 * 推送常量也是裸字节，长度由业务层决定（上限 128 字节）。
 */
class SceneRenderer {
public:
    SceneRenderer(service::IRenderService* rhi, service::AssetService* assets,
                  service::rhi::VertexLayoutDesc terrainLayout, service::rhi::GraphicsPipelineState waterPipeline = {});
    ~SceneRenderer();

    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    // ==================== 区块数据接口 ====================
    /// @param vertexBytes 顶点数据（长度必须是 m_terrainStride 的整数倍）。
    void OnChunkMeshReady(uint64_t chunkKey, std::vector<std::byte>&& vertexBytes, std::vector<uint32_t>&& indices,
                          const glm::vec3& aabbMin, const glm::vec3& aabbMax);

    void OnChunkUnloaded(uint64_t chunkKey);

    // ==================== 统一渲染接口 ====================
    void BeginScene();

    void SubmitMesh(const RenderMesh& mesh, service::ShaderPtr shader, const service::TexturePtr& diffuseTex,
                    std::span<const std::byte> pushConstants = {});

    void SubmitInstancedMesh(const RenderMesh& mesh, service::ShaderPtr shader, const service::TexturePtr& diffuseTex,
                             std::span<const std::byte> instanceData, uint32_t instanceStride);

    // ==================== 水面（透明）渲染接口 ====================
    void SubmitWaterChunk(uint64_t chunkKey, std::vector<std::byte>&& vertexBytes, std::vector<uint32_t>&& indices,
                          const glm::vec3& aabbMin, const glm::vec3& aabbMax);
    void RemoveWaterChunk(uint64_t chunkKey);

    // 接收统一的 Frustum 进行剔除
    void EndScene(const Frustum& frustum, const service::ShaderPtr& terrainShader,
                  const service::TexturePtr& atlasTexture);

    void Clear();

private:
    struct ChunkRenderData {
        std::vector<std::byte> vertices;
        std::vector<uint32_t> indices;
        glm::vec3 aabbMin{0.0f};
        glm::vec3 aabbMax{0.0f};
    };

    struct ChunkMeshData {
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
        uint32_t vertexCount = 0;
    };

    struct GlobalGeometry {
        std::vector<std::byte> vertices;
        std::vector<uint32_t> indices;
        std::unordered_map<uint64_t, ChunkMeshData> chunkMeshes;
        size_t vertexCursor = 0;
        size_t indexCursor = 0;
    };

    struct DrawCommand {
        enum class Type : std::uint8_t { Mesh, InstancedMesh } type;
        RenderMesh mesh;
        service::ShaderPtr shader = nullptr;
        service::TexturePtr diffuse;
        std::vector<std::byte> data;
        std::vector<std::byte> instances;
        uint32_t instanceStride = 0;
    };

    struct WaterChunk {
        RenderMesh mesh;
        glm::vec3 aabbMin;
        glm::vec3 aabbMax;
    };

    [[nodiscard]] uint32_t VertexCount(const std::vector<std::byte>& bytes) const {
        return m_terrainStride != 0 ? static_cast<uint32_t>(bytes.size() / m_terrainStride) : 0;
    }

    void TriggerAsyncRebuild();
    void ProcessPendingRebuild();
    void AppendIncremental(uint64_t key, const ChunkRenderData& data);

    service::IRenderService* m_rhi = nullptr;
    service::AssetService* m_assets = nullptr;

    /// 业务层给的顶点布局：决定缓冲容量换算与顶点计数，引擎不需要知道字段名。
    service::rhi::VertexLayoutDesc m_terrainLayout;
    uint32_t m_terrainStride = 0;

    std::unique_ptr<Eng::tool::Log> m_logger = std::make_unique<Eng::tool::Log>();

    // CPU 侧权威副本
    std::unordered_map<uint64_t, ChunkRenderData> m_allChunks;
    mutable std::mutex m_chunkDataMutex;

    // GPU 侧常驻资源
    service::BufferPtr m_terrainVbo;
    service::BufferPtr m_terrainIbo;
    service::BufferPtr m_indirectBuffer;
    size_t m_terrainVboCapacityBytes = 0;
    size_t m_terrainIboCapacityBytes = 0;
    size_t m_indirectBufferCapacityBytes = 0;

    std::unordered_map<uint64_t, ChunkMeshData> m_chunkMeshTable;
    size_t m_vertexCursor = 0;
    size_t m_indexCursor = 0;
    size_t m_garbageVertices = 0;
    size_t m_garbageIndices = 0;

    // 异步重建
    std::mutex m_pendingMutex;
    std::unique_ptr<GlobalGeometry> m_pendingGeometry;
    std::atomic<bool> m_rebuildInProgress{false};
    std::unique_ptr<Eng::tool::RAIIThread> m_rebuildThread;

    // 用于在后台重建期间挂起新到的网格
    std::unordered_map<uint64_t, ChunkRenderData> m_deferredAppends;

    // 每帧指令队列
    std::vector<service::rhi::DrawIndexedIndirectCommand> m_indirectCommands;
    std::vector<DrawCommand> m_drawQueue;

    // 水面资源
    service::ShaderPtr m_waterShader;
    std::unordered_map<uint64_t, WaterChunk> m_waterChunks;
};

}  // namespace Eng::client