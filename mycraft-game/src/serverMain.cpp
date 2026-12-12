// Mycraft 专用服务端入口：无窗口、无渲染，只跑世界权威与网络。
//
// 权威模型与客户端兼任主机时一致：方块改动必须由这里落地再广播；掉落物、
// 猪、玩家状态也以服务端的模拟结果为准。客户端各自按同一种子生成地形，
// 所以网络上只传"改过的格子"。
#include <MyCraft/core.hpp>
#include <MyCraft/platform.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "game/entity/EntityWorld.h"
#include "game/entity/PigWorld.h"
#include "game/net/NetSession.h"
#include "game/app/AppSettings.h"
#include "game/app/WorldStore.h"
#include "game/server/WorldGenerator.h"
#include "game/world/TerrainWorld.h"

namespace {

const mc::Logger g_log{"server"};

// 距离校验：与客户端兼任主机时的口径一致。
constexpr float kEditReach = 8.0F;
constexpr float kDropReach = 4.0F;
constexpr float kPickupSlack = 2.0F;
constexpr float kPigStateInterval = 0.1F;
constexpr float kAutosaveInterval = 10.0F;

volatile std::sig_atomic_t g_stop = 0;

void onSignal(int) { g_stop = 1; }

struct PeerWorld {
    glm::vec3 position{0.0F};
    std::uint32_t seed = 0U;
};

void printUsage() {
    std::fputs("用法：mycraft-server [选项]\n"
               "  --world <id>   打开 saves/<id>（不存在则新建）\n"
               "  --port <n>     监听端口（默认 47811）\n"
               "  --name <s>     房主名字（显示在客户端名单里）\n"
               "  --seed <n>     新世界种子（默认 114514）\n",
               stdout);
}

[[nodiscard]] std::string resolveWorldId(std::string_view requested, std::uint32_t seed) {
    if (!requested.empty()) {
        if (game::app::loadWorldMeta(requested).has_value()) {
            return std::string(requested);
        }
        return game::app::createWorld(requested, std::to_string(seed));
    }
    return game::app::createWorld("Dedicated Server", std::to_string(seed));
}

[[nodiscard]] std::uint16_t spawnIdForBlock(const mc::GameData& data, mc::BlockId block) {
    const mc::ItemId item = data.GetItemForBlock(block);
    return item;
}

}  // namespace

int main(int argc, char* argv[]) {
    // 服务端日志同样固定 UTF-8；先把控制台代码页切到 65001。
    mc::useUtf8Console();
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    std::string world_id;
    std::uint16_t port = 47811U;
    std::string host_name = "Server";
    std::uint32_t seed = 114514U;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            printUsage();
            return 0;
        }
        if (arg == "--world" && i + 1 < argc) {
            world_id = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            port = static_cast<std::uint16_t>(std::stoul(argv[++i]));
        } else if (arg == "--name" && i + 1 < argc) {
            host_name = argv[++i];
        } else if (arg == "--seed" && i + 1 < argc) {
            seed = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        } else {
            std::fprintf(stderr, "未知参数：%s（--help 查看全部）\n", arg.c_str());
            return 2;
        }
    }

    mc::Config config;
    config.app_name = "Mycraft Server";
    config.features = mc::Feature::Network;
    config.log_level = mc::LogLevel::Info;
    if (const mc::Status status = mc::init(config); !status) {
        mc::shutdown();
        return 1;
    }
    // 资产根要在引擎初始化之后解析：executableDirectory() 依赖引擎已就绪。
    const std::string assets_root = game::app::resolveAssetsRoot("assets");

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    mc::GameData data;
    const std::vector<mc::Diagnostic> diagnostics = mc::DataLoader::Load(assets_root, data);
    for (const mc::Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == mc::Severity::Error) {
            g_log.warn("data: {}", diagnostic.message);
        }
    }
    g_log.info("data    : {} blocks, {} items", data.Count(), data.ItemCount());

    const std::string id = resolveWorldId(world_id, seed);
    const std::optional<game::app::WorldMeta> meta = game::app::loadWorldMeta(id);
    if (!meta.has_value()) {
        g_log.error("world   : 无法打开 {}", id);
        mc::shutdown();
        return 1;
    }
    g_log.info("world   : {}（种子 {}，目录 {}）", meta->id, meta->seed, meta->directory);

    game::world::TerrainWorld terrain;
    if (!terrain.initialize(data, meta->seed)) {
        g_log.error("terrain : 初始化失败");
        mc::shutdown();
        return 1;
    }
    const game::app::BlockEditsLoad edits = game::app::loadBlocks(meta->directory);
    terrain.setEdits(edits.edits);
    if (edits.migrated_from_legacy) {
        g_log.info("blocks  : 旧 changes.json 导入 {} 格", edits.edits.size());
    }

    const int spawn_x = static_cast<int>(std::floor(meta->spawn.x));
    const int spawn_z = static_cast<int>(std::floor(meta->spawn.z));
    const int spawn_chunk_x = game::world::worldToChunk(spawn_x, game::CHUNK_SIZE_X);
    const int spawn_chunk_z = game::world::worldToChunk(spawn_z, game::CHUNK_SIZE_Z);
    terrain.ensureAround(spawn_chunk_x, spawn_chunk_z, 2);
    const glm::vec3 spawn(static_cast<float>(spawn_x) + 0.5F,
                          static_cast<float>(terrain.surfaceY(spawn_x, spawn_z) + 1),
                          static_cast<float>(spawn_z) + 0.5F);

    game::entity::EntityWorld items;
    game::entity::PigWorld pigs;
    // 服务端的猪是权威：客户端连上来只镜像，不自己生成。
    for (int i = 0; i < 4; ++i) {
        const glm::vec3 near = spawn + glm::vec3(static_cast<float>(i * 2 - 3), 0.0F, -4.0F);
        if (!pigs.spawn_on_ground(terrain, near, glm::vec2(spawn.x, spawn.z), 1.0F + static_cast<float>(i),
                                  static_cast<std::uint32_t>(meta->seed + i + 1U), 0.0F)) {
            g_log.warn("pig     : 第 {} 只猪找不到落点，跳过", i);
        }
    }
    std::uint16_t next_pig_id = 1U;
    for (auto& pig : pigs.pigsMutable()) {
        pig.net_id = next_pig_id++;
    }
    g_log.info("pig     : {} 只（同步 id 1..{}）", pigs.pigs().size(), next_pig_id - 1U);

    game::net::NetServer server;
    const mc::Status started = server.start("0.0.0.0", port, meta->seed, host_name, spawn.x, spawn.y, spawn.z);
    if (!started) {
        g_log.error("net     : {}", mc::errorText(started.error()));
        mc::shutdown();
        return 1;
    }
    g_log.info("net     : 监听 0.0.0.0:{}（种子 {}，出生点 {:.1f},{:.1f},{:.1f}）", port, meta->seed, spawn.x,
               spawn.y, spawn.z);

    std::unordered_map<std::uint16_t, PeerWorld> peers;
    std::uint16_t next_item_id = 1U;
    std::uint64_t saved_revision = terrain.revision();
    float pig_state_timer = 0.0F;
    float autosave_timer = 0.0F;
    mc::Clock clock;

    while (g_stop == 0) {
        const float dt = static_cast<float>(std::min(clock.tick(), 0.1));
        game::net::ServerEvents events;
        server.pump(dt, events);

        for (const game::net::PlayerJoined& joined : events.joined) {
            g_log.info("net     : {} 加入（在线 {}）", joined.name, server.peerCount());
            std::size_t sent = 0;
            for (const game::world::TerrainWorld::BlockEdit& edit : terrain.edits()) {
                if (server.sendTo(joined.id, game::net::encodeBlockEdit(edit.x, edit.y, edit.z, edit.id))) {
                    ++sent;
                }
            }
            for (const game::entity::DroppedItem& item : items.items()) {
                server.sendTo(joined.id, game::net::encodeItemSpawn(
                                             item.id, item.position.x, item.position.y, item.position.z,
                                             item.stack.type, static_cast<std::uint16_t>(item.stack.count)));
            }
            for (const game::entity::PigWorld::Pig& pig : pigs.pigs()) {
                server.sendTo(joined.id, game::net::encodePigSpawn(pig.net_id, pig.position.x, pig.position.y,
                                                                   pig.position.z, pig.yaw_degrees));
            }
            g_log.info("net     : 向 {} 补发 {} 处方块改动、{} 件掉落物、{} 只猪", joined.name, sent,
                       items.items().size(), pigs.pigs().size());
        }
        for (const std::uint16_t left : events.left) {
            peers.erase(left);
            g_log.info("net     : 客户端 {} 断开（在线 {}）", left, server.peerCount());
        }
        for (const game::net::RemotePlayerState& state : events.states) {
            PeerWorld& peer = peers[state.id];
            peer.position = glm::vec3(state.x, state.y, state.z);
            // 没加载的区块补上：方块校验和掉落物物理都要读到它。
            terrain.ensureAround(game::world::worldToChunk(static_cast<int>(std::floor(state.x)), game::CHUNK_SIZE_X),
                                 game::world::worldToChunk(static_cast<int>(std::floor(state.z)), game::CHUNK_SIZE_Z), 2);
        }
        for (const game::net::BlockEditRequest& request : events.edits) {
            const auto peer = peers.find(request.player_id);
            const glm::vec3 reference = peer != peers.end() ? peer->second.position : spawn;
            const glm::vec3 target(static_cast<float>(request.x), static_cast<float>(request.y),
                                   static_cast<float>(request.z));
            if (glm::length(target - reference) > kEditReach) {
                continue;
            }
            const mc::BlockId old_block = terrain.blockAt(request.x, request.y, request.z);
            const mc::BlockId block =
                request.action == game::net::EditAction::Break ? mc::AIR_ID : request.block;
            if (!terrain.setBlock(request.x, request.y, request.z, block)) {
                continue;
            }
            // 请求者也要收回显：它本地是等 BlockEdit 才写的。
            server.sendTo(request.player_id, game::net::encodeBlockEdit(request.x, request.y, request.z, block));
            server.broadcastExcept(game::net::encodeBlockEdit(request.x, request.y, request.z, block),
                                   request.player_id);
            if (block == mc::AIR_ID && old_block != mc::AIR_ID) {
                const mc::ItemId item = data.GetItemForBlock(old_block);
                if (item != mc::NO_ITEM) {
                    const mc::ItemStack stack = mc::MakeItemStack(data, item, 1);
                    const glm::vec3 at(static_cast<float>(request.x) + 0.5F, static_cast<float>(request.y),
                                       static_cast<float>(request.z) + 0.5F);
                    const std::uint16_t item_id = items.spawnItem(at, stack);
                    if (item_id != 0U) {
                        server.broadcast(game::net::encodeItemSpawn(item_id, at.x, at.y, at.z, stack.type,
                                                                    static_cast<std::uint16_t>(stack.count)));
                    }
                }
            }
        }
        for (const game::net::ItemPickupRequest& request : events.item_requests) {
            const game::entity::DroppedItem* item = items.findItem(request.id);
            const auto peer = peers.find(request.player_id);
            if (item == nullptr || peer == peers.end()) {
                continue;
            }
            if (glm::length(item->position - (peer->second.position + glm::vec3(0.0F, 1.0F, 0.0F))) >
                game::entity::EntityWorld::kPickupRadius + kPickupSlack) {
                continue;
            }
            const std::uint16_t type = item->stack.type;
            const std::uint16_t count = static_cast<std::uint16_t>(item->stack.count);
            if (!items.removeItem(request.id)) {
                continue;
            }
            server.sendTo(request.player_id, game::net::encodeItemTaken(request.id, type, count));
            server.broadcastExcept(game::net::encodeItemDespawn(request.id), request.player_id);
        }
        for (const game::net::ItemDropRequest& request : events.item_drops) {
            const auto peer = peers.find(request.player_id);
            if (peer == peers.end()) {
                continue;
            }
            const glm::vec3 at(request.x, request.y, request.z);
            if (glm::length(at - peer->second.position) > kDropReach) {
                continue;
            }
            const mc::ItemStack stack = mc::MakeItemStack(data, request.type, static_cast<int>(request.count));
            const std::uint16_t item_id = items.spawnItem(at, stack, glm::vec3(request.vx, request.vy, request.vz));
            if (item_id != 0U) {
                server.broadcast(game::net::encodeItemSpawn(item_id, at.x, at.y, at.z, stack.type,
                                                            static_cast<std::uint16_t>(stack.count)));
            }
        }

        pigs.update(dt, terrain);
        items.update(dt, terrain);
        pig_state_timer += dt;
        if (pig_state_timer >= kPigStateInterval) {
            pig_state_timer = 0.0F;
            for (const game::entity::PigWorld::Pig& pig : pigs.pigs()) {
                if (pig.net_id != 0U) {
                    server.broadcast(game::net::encodePigState(pig.net_id, pig.position.x, pig.position.y,
                                                               pig.position.z, pig.yaw_degrees));
                }
            }
        }
        autosave_timer += dt;
        if (autosave_timer >= kAutosaveInterval) {
            autosave_timer = 0.0F;
            if (terrain.revision() != saved_revision) {
                game::app::saveBlocks(meta->directory, terrain);
                saved_revision = terrain.revision();
            }
            game::app::touchWorld(meta->directory);
        }
        // 20Hz 服务端 tick；网络在 pump 里是非阻塞的。
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    g_log.info("server  : 停止，保存方块覆盖层…");
    server.close();
    game::app::saveBlocks(meta->directory, terrain);
    game::app::touchWorld(meta->directory);
    mc::shutdown();
    return 0;
}
