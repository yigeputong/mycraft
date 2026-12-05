#include "game/tool/SelfTest.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "game/core/World.h"
#include "game/core/ecs/PhysicsSystem.h"
#include "game/core/ecs/System.h"
#include "game/data/DataLoader.h"
#include "game/data/GameData.h"
#include "game/server/ServerEntity.h"
#include "game/server/WorldGenerator.h"
#include "game/server/WorldSave.h"

namespace game::tool {
namespace {

constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
constexpr std::uint64_t kFnvPrime = 1099511628211ull;
constexpr int kInventorySlots = 36;
constexpr float kTickSeconds = 0.05f;  // 20 TPS
constexpr float kPlayerHalfWidth = 0.3f;
constexpr float kPlayerHalfHeight = 0.9f;
constexpr float kDropHeightAboveSurface = 20.0f;
constexpr std::int32_t kPositionScale = 1000;  // 量化到 1e-3
constexpr const char* kSelfTestPlayerName = "SelftestPlayer";
constexpr const char* kSelfTestWorldName = "selftest";

void HashBytes(std::uint64_t& h, const void* data, std::size_t size) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        h ^= static_cast<std::uint64_t>(p[i]);
        h *= kFnvPrime;
    }
}

void HashU32(std::uint64_t& h, std::uint32_t v) {
    HashBytes(h, &v, sizeof(v));
}

void HashU64(std::uint64_t& h, std::uint64_t v) {
    HashBytes(h, &v, sizeof(v));
}

void HashBool(std::uint64_t& h, bool v) {
    HashU32(h, v ? 1u : 0u);
}

// 浮点先量化，跨平台/跨优化级别的 FMA 差异不会抖掉哈希
std::int32_t Quantize(float v) {
    return static_cast<std::int32_t>(std::lround(static_cast<double>(v) * kPositionScale));
}

void HashFloat(std::uint64_t& h, float v) {
    HashU32(h, static_cast<std::uint32_t>(Quantize(v)));
}

void HashVec3(std::uint64_t& h, const glm::vec3& v) {
    HashFloat(h, v.x);
    HashFloat(h, v.y);
    HashFloat(h, v.z);
}

std::string FormatVec3(const glm::vec3& v) {
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "(%.3f, %.3f, %.3f)", static_cast<double>(v.x), static_cast<double>(v.y),
                  static_cast<double>(v.z));
    return buffer;
}

}  // namespace

int RunSelfTest(const SelfTestOptions& options) {
    std::printf("[selftest] start assets=%s seed=%u radius=%d ticks=%d\n", options.assets_root.c_str(),
                static_cast<unsigned>(options.seed), options.chunk_radius, options.physics_ticks);

    // ---------- 1. 数据层 ----------
    game::data::GameData registry;
    const std::vector<game::data::Diagnostic> diagnostics = game::data::DataLoader::Load(options.assets_root, registry);
    game::data::LogDiagnostics(diagnostics);
    if (!registry.IsLoaded()) {
        std::printf("[selftest] FAIL: block data did not load from %s\n", options.assets_root.c_str());
        return 1;
    }

    std::uint64_t digest = kFnvOffset;
    HashU64(digest, registry.Hash());
    HashU32(digest, static_cast<std::uint32_t>(registry.Count()));
    HashU32(digest, static_cast<std::uint32_t>(registry.ItemCount()));
    std::printf("[selftest] data    blocks=%zu items=%zu hash=0x%016llx\n", registry.Count(), registry.ItemCount(),
                static_cast<unsigned long long>(registry.Hash()));

    // ---------- 2. 地形层 ----------
    game::server::TerrainGenerator terrain(options.seed, registry);
    if (!terrain.IsDataValid()) {
        std::printf("[selftest] FAIL: terrain is missing required blocks:");
        for (const std::string& name : terrain.MissingBlocks())
            std::printf(" %s", name.c_str());
        std::printf("\n");
        return 1;
    }

    std::unordered_map<std::uint64_t, game::Chunk> chunks;
    const int side = options.chunk_radius * 2 + 1;
    chunks.reserve(static_cast<std::size_t>(side) * static_cast<std::size_t>(side));

    std::uint64_t terrain_hash = kFnvOffset;
    std::uint64_t non_air_blocks = 0;
    for (int chunk_z = -options.chunk_radius; chunk_z <= options.chunk_radius; ++chunk_z) {
        for (int chunk_x = -options.chunk_radius; chunk_x <= options.chunk_radius; ++chunk_x) {
            game::Chunk chunk = terrain.GenerateChunk(chunk_x, chunk_z);
            for (const game::BlockId block : chunk.blocks) {
                if (block != game::AIR_ID)
                    ++non_air_blocks;
                HashU32(terrain_hash, block);
            }
            // Chunk 是平凡可复制类型，move 与 copy 等价，这里直接拷贝
            chunks.emplace(game::ChunkKey(chunk_x, chunk_z), chunk);
        }
    }
    HashU64(digest, terrain_hash);
    HashU64(digest, non_air_blocks);
    std::printf("[selftest] terrain chunks=%zu nonAir=%llu hash=0x%016llx\n", chunks.size(),
                static_cast<unsigned long long>(non_air_blocks), static_cast<unsigned long long>(terrain_hash));

    // 未生成的区块视作空气：自检只在已生成范围内下落，语义明确
    const auto is_solid_at = [&chunks, &registry](int wx, int wy, int wz) -> bool {
        const auto it = chunks.find(game::ChunkKey(game::WorldToChunkX(wx), game::WorldToChunkZ(wz)));
        if (it == chunks.end())
            return false;
        const game::BlockId block = game::ChunkGet(it->second, game::WorldToLocalX(wx), wy, game::WorldToLocalZ(wz));
        return registry.IsPhysicsSolid(block);
    };

    // ---------- 3. 物理层 ----------
    game::server::ServerEntityManager world;
    const game::core::ecs::ECSEntityId entity_id = world.CreateEntity();
    game::server::ServerEntity* player = world.GetEntity(entity_id);
    if (player == nullptr) {
        std::printf("[selftest] FAIL: could not create entity\n");
        return 1;
    }

    const int surface_y = terrain.GetHeight(8, 8);
    player->transform.position = glm::vec3(8.5f, static_cast<float>(surface_y) + kDropHeightAboveSurface, 8.5f);
    player->velocity = game::core::ecs::VelocityComponent{};
    player->aabb = game::core::ecs::AABBComponent{};
    player->aabb->halfExtents = glm::vec3(kPlayerHalfWidth, kPlayerHalfHeight, kPlayerHalfWidth);
    player->aabb->positionIsFeet = true;

    game::core::ecs::SystemContext context;
    context.playerPos = player->transform.position;
    context.isSolidAt = is_solid_at;

    game::core::ecs::PhysicsSystem<game::server::ServerEntityManager> physics;
    for (int tick = 0; tick < options.physics_ticks; ++tick) {
        context.dt = kTickSeconds;
        physics.Update(world, context);
    }

    const glm::vec3 rest_position = player->transform.position;
    const bool on_ground = player->velocity->onGround;
    HashVec3(digest, rest_position);
    HashBool(digest, on_ground);
    std::printf("[selftest] physics rest=%s onGround=%d surfaceY=%d\n", FormatVec3(rest_position).c_str(),
                on_ground ? 1 : 0, surface_y);

    if (!on_ground) {
        std::printf("[selftest] FAIL: entity never landed within %d ticks\n", options.physics_ticks);
        return 1;
    }

    // ---------- 4. 存档层 ----------
    const std::string seed_text = std::to_string(options.seed);
    const std::string world_id = game::server::WorldSave::CreateNewWorld(kSelfTestWorldName, seed_text);
    if (world_id.empty()) {
        std::printf("[selftest] FAIL: CreateNewWorld returned empty id\n");
        return 1;
    }

    std::vector<game::server::BlockChange> changes;
    changes.push_back({8, surface_y, 8, registry.Get("mycraft:stone").id});
    changes.push_back({9, surface_y, 8, registry.Get("mycraft:dirt").id});
    changes.push_back({8, surface_y + 1, 8, registry.Get("mycraft:dandelion").id});

    std::array<game::ItemStack, kInventorySlots> inventory{};
    const game::BlockId stone_id = registry.Get("mycraft:stone").id;
    inventory[0] = game::MakeItemStack(registry, registry.GetItemForBlock(stone_id), 7);
    if (const game::data::ItemDefinition* stick = registry.FindItem("mycraft:stick"); stick != nullptr)
        inventory[1] = game::MakeItemStack(registry, stick->id, 3);

    const glm::vec3 spawn_point(0.5f, static_cast<float>(surface_y) + 1.0f, 0.5f);
    const float saved_yaw = 90.0f;
    const float saved_pitch = -10.0f;

    {
        game::server::WorldSave save(world_id);
        game::server::WorldMetadata meta;
        meta.worldId = world_id;
        meta.displayName = kSelfTestWorldName;
        meta.seed = options.seed;
        meta.lastPlayedTime = 0;
        save.SaveLevel(meta, spawn_point);
        save.SaveChanges(changes, registry);
        save.SavePlayer(kSelfTestPlayerName, rest_position, saved_yaw, saved_pitch, inventory, registry);
    }

    game::server::WorldSave reloaded(world_id);
    game::server::WorldMetadata meta_out;
    glm::vec3 spawn_out(0.0f);
    if (!reloaded.LoadLevel(meta_out, spawn_out)) {
        std::printf("[selftest] FAIL: level.json did not load back\n");
        if (!options.keep_world)
            game::server::WorldSave::DeleteWorld(world_id);
        return 1;
    }

    const std::vector<game::server::BlockChange> changes_out = reloaded.LoadChanges(registry);
    std::array<game::ItemStack, kInventorySlots> inventory_out{};
    glm::vec3 position_out(0.0f);
    float yaw_out = 0.0f;
    float pitch_out = 0.0f;
    const bool player_loaded =
        reloaded.LoadPlayer(kSelfTestPlayerName, position_out, yaw_out, pitch_out, inventory_out, registry);

    bool save_ok = player_loaded;
    if (changes_out.size() != changes.size()) {
        save_ok = false;
    } else {
        for (std::size_t i = 0; i < changes.size(); ++i) {
            const game::server::BlockChange& a = changes[i];
            const game::server::BlockChange& b = changes_out[i];
            if (a.x != b.x || a.y != b.y || a.z != b.z || a.block != b.block) {
                save_ok = false;
                break;
            }
        }
    }
    if (inventory_out[0].type != inventory[0].type || inventory_out[0].count != inventory[0].count ||
        inventory_out[1].type != inventory[1].type || inventory_out[1].count != inventory[1].count) {
        save_ok = false;
    }

    HashU32(digest, static_cast<std::uint32_t>(changes_out.size()));
    for (const game::server::BlockChange& change : changes_out) {
        HashU32(digest, static_cast<std::uint32_t>(change.x));
        HashU32(digest, static_cast<std::uint32_t>(change.y));
        HashU32(digest, static_cast<std::uint32_t>(change.z));
        HashU32(digest, change.block);
    }
    for (int slot = 0; slot < 2; ++slot) {
        HashU32(digest, inventory_out[slot].type);
        HashU32(digest, static_cast<std::uint32_t>(inventory_out[slot].count));
    }
    HashVec3(digest, position_out);
    HashFloat(digest, yaw_out);
    HashFloat(digest, pitch_out);
    HashVec3(digest, spawn_out);

    std::printf("[selftest] save    changes=%zu inventory=[%u x%d, %u x%d] spawn=%s roundtrip=%s\n", changes_out.size(),
                inventory_out[0].type, inventory_out[0].count, inventory_out[1].type, inventory_out[1].count,
                FormatVec3(spawn_out).c_str(), save_ok ? "ok" : "MISMATCH");

    if (!options.keep_world)
        game::server::WorldSave::DeleteWorld(world_id);

    if (!save_ok) {
        std::printf("[selftest] FAIL: save round-trip mismatch\n");
        return 1;
    }

    // ---------- 摘要 ----------
    std::printf("[selftest] DIGEST  0x%016llx\n", static_cast<unsigned long long>(digest));

    if (options.expect_digest != 0 && options.expect_digest != digest) {
        std::printf("[selftest] FAIL: expected 0x%016llx\n", static_cast<unsigned long long>(options.expect_digest));
        return 1;
    }

    std::printf("[selftest] result  OK\n");
    return 0;
}

}  // namespace game::tool