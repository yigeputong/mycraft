#pragma once
#include <atomic>
#include <condition_variable>
#include <glm/glm.hpp>
#include <memory>
#include <mutex>
#include <queue>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "MyCraft/tool/Log.hpp"
#include "MyCraft/tool/MemoryTransport.hpp"
#include "MyCraft/tool/MessageReader.hpp"
#include "MyCraft/tool/RAIIThread.hpp"
#include "MyCraft/tool/Transport.hpp"
#include "MyCraft/tool/UniqueFunction.hpp"

#include "game/Protocol.h"
#include "game/core/BlockRegistry.h"
#include "game/core/Physics.h"
#include "game/core/World.h"
#include "game/core/ecs/System.h"
#include "game/data/ItemTypes.h"
#include "game/server/Components.h"
#include "game/server/ServerEntity.h"
#include "game/server/WorldGenerator.h"
#include "game/server/WorldSave.h"

namespace game::server {

class GameServer {
public:
    bool Start(uint16_t port, const std::string& worldId, bool useMemory = false);
    void Stop();
    bool IsRunning() const { return m_running.load(); }
    std::shared_ptr<Eng::tool::MemoryPipe> GetMemoryPipe() const;
    size_t GetChunkCount() const { return m_chunks.size(); }

    GenPhase GetChunkProgress(int cx, int cz) const;
    // 最近一次 Start() 失败的原因（面向玩家的一句话，含可执行建议）。
    // 成功时为空；每次 Start() 进入时先清空。
    [[nodiscard]] const std::string& GetLastStartError() const { return m_lastStartError; }

private:
    // ==================== 生命周期 ====================
    static constexpr float TPS = 20.0f;
    std::thread m_thread;
    std::atomic<bool> m_running{false};

    // ==================== 网络与注册表 ====================
    std::unique_ptr<Eng::tool::IServerTransport> m_server;
    std::unique_ptr<Eng::tool::Log> m_logger = std::make_unique<Eng::tool::Log>();
    game::BlockRegistry m_registry;

    // ==================== ECS 世界 ====================
    ServerEntityManager m_ecsWorld;
    mutable std::mutex m_worldMutex;

    // 网络 ID <-> ECS ECSEntityId 映射
    std::unordered_map<uint32_t, game::core::ecs::ECSEntityId> m_netToEcsMap;
    std::unordered_map<game::core::ecs::ECSEntityId, uint32_t> m_ecsToNetMap;
    uint32_t m_nextNetEntityId = 1;

    // 协议版本不符的连接：已发 ServerDisconnect，之后不再处理它的任何消息。
    // 引擎的 IServerTransport 没有 Kick 接口，所以"断开"只能靠客户端收到通知后自己关连接，
    // 服务端这边负责的是"不再理会它"。只在网络回调线程读写，无需加锁。
    std::unordered_set<int> m_rejectedClients;

    static constexpr float REACH_DISTANCE = 5.0f;

    // ==================== 世界数据 ====================
    std::unique_ptr<TerrainGenerator> m_terrain;
    std::unordered_map<uint64_t, Chunk> m_chunks;
    uint32_t m_worldSeed = 0;
    glm::vec3 m_spawnPos{0.0f, 256.0f, 0.0f};

    struct PendingChunkRequest {
        int clientId;
        int cx, cz;
    };
    std::queue<PendingChunkRequest> m_chunkQueue;

    // ==================== 存档 ====================
    // 最近一次启动失败原因，供 UI 直接展示，不要求玩家去翻日志
    std::string m_lastStartError;
    std::unique_ptr<WorldSave> m_save;
    std::unordered_map<uint64_t, std::vector<BlockChange>> m_pendingChanges;
    bool m_dirty = false;
    float m_saveAccum = 0.0f;
    static constexpr float kSaveIntervalSec = 10.0f;

    // ==================== 跨平台流水线 ====================
    struct InFlightChunk {
        uint64_t key = 0;
        std::unique_ptr<ChunkGenContext> ctx;
        std::atomic<GenPhase> phase{GenPhase::Empty};
    };
    static constexpr size_t MAX_CONCURRENT_GENERATING = 64;

    mutable std::shared_mutex m_genMutex;
    std::unordered_map<uint64_t, std::shared_ptr<InFlightChunk>> m_generatingChunks;

    std::vector<std::unique_ptr<Eng::tool::RAIIThread>> m_workers;
    std::mutex m_taskMutex;
    std::condition_variable m_taskCv;
    std::queue<Eng::tool::UniqueFunction> m_taskQueue;
    std::atomic<bool> m_workersStop{false};

    struct ChunkResult {
        uint64_t key;
        std::unique_ptr<Chunk> chunk;
    };
    std::mutex m_resultMutex;
    std::queue<ChunkResult> m_resultQueue;
    std::unordered_map<uint64_t, std::vector<int>> m_waitingClients;

    void StartWorkers(uint32_t seed);
    void StopWorkers();
    void WorkerLoop(uint32_t seed, const std::stop_token& st);
    void DrainChunkResults();
    void SendChunkTo(int clientId, const Chunk& chunk);

    // ==================== ECS 辅助 ====================
    game::core::ecs::ECSEntityId CreateNetworkEntity(uint32_t& outNetId);
    ServerEntity* GetEntityByNetId(uint32_t netId);

    void SpawnItemDrop(const glm::vec3& pos, game::data::ItemId id);
    void TickEntities(float dt);

    // ==================== 性能指标 ====================
    float m_lastTickMs = 0.0f;

    // ==================== 核心方法 ====================
    void Run();
    void HandleMessage(int clientId, const std::vector<uint8_t>& data);
    void ApplyPlayerInput(int clientId, const net::PlayerInput& in);
    void TickWorld(float dt);

    // ==================== 世界查询/修改 ====================
    Chunk* GetCachedChunk(int cx, int cz);
    BlockId GetBlockAt(int wx, int wy, int wz) const;
    void SetBlockAt(int wx, int wy, int wz, BlockId id);
    bool IsInsidePlayer(ServerEntity& playerEntity, int bx, int by, int bz);
    void SendInventoryUpdate(int clientId);
    void HandleClickContainer(int clientId, Eng::tool::MessageReader& r);

    // ==================== 交互 ====================
    void HandleDig(ServerEntity& playerEntity);
    void HandlePlace(ServerEntity& playerEntity, game::data::ItemId itemType);
    void AddToInventory(ServerEntity& playerEntity, game::data::ItemId id, int count);
    void RejectClient(int clientId, const std::string& reason);

    // ==================== 广播 ====================
    void BroadcastWorldState();
    void BroadcastBlockChange(int bx, int by, int bz, BlockId id);

    // ==================== 碰撞 ====================
    bool IsSolidAt(int wx, int wy, int wz) const;
    bool AABBCollides(const glm::vec3& pos) const;
};

}  // namespace game::server