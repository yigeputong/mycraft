#include "game/app/WorldSession.h"

#include <MyCraft/core.hpp>
#include <cmath>
#include <utility>

#include "game/app/Pigs.h"
#include "game/app/WorldStore.h"

namespace game::app {

namespace {
const mc::Logger g_log{"app"};
}  // namespace

bool enterWorld(WorldSession& session, std::string_view id, const Radii& radii) {
            const auto meta = loadWorldMeta(id);
            if (!meta.has_value()) {
                g_log.warn("world   : {} 没有可用的 level.json", id);
                return false;
            }
            // 区块键只由坐标决定：先清数据、再清 GPU 网格，两个世界才不会拼在一起。
            session.terrain.clearChunks();
            session.terrain_world.reset();
            if (!session.terrain_world.initialize(session.data, meta->seed)) {
                g_log.error("world   : {} 地形初始化失败", id);
                return false;
            }
            session.current_world_id = meta->id;
            session.current_world_dir = meta->directory;
            session.world_seed = meta->seed;
            // 覆盖层要在任何 ensureAround() 之前装好：区块生成完就立刻算光照，
            // 晚一步的话挖开的洞穴会按原始地形算光，画面要等下一次重建才正确。
            BlockEditsLoad loaded_blocks = loadBlocks(session.current_world_dir);
            session.terrain_world.setEdits(std::move(loaded_blocks.edits));
            session.last_saved_revision = session.terrain_world.revision();
            // 旧存档（changes.json）导入成功后立刻落一份 blocks.bin，下次直接读新格式。
            if (loaded_blocks.migrated_from_legacy) {
                saveBlocks(session.current_world_dir, session.terrain_world);
                g_log.info("blocks  : 迁移完成（{} 格写入 blocks.bin）", session.terrain_world.edits().size());
            }
            session.world_active = false;
            // 上一个世界的掉落物不属于这里，进世界先清空。
            session.items.clear();

            if (const auto saved = loadPlayer(session.current_world_dir, session.data)) {
                session.player = saved->player;
                session.state.hotbar_index = saved->hotbar;
                session.state.inventory = saved->inventory;
            } else {
                // 第一次进这个世界（或旧客户端建的目录）：脚底高度以地形为准，
                // level.json 里的 spawnY 只是记录用的参考值。背包/快捷栏也清空，
                // 免得把上一个世界的背包带进来再写进这个世界的 player.json。
                session.player = game::player::State{};
                session.state.inventory.fill(mc::ItemStack{});
                // 新世界发一套创造模式快捷栏：否则 HUD 是空的、E 打开的背包里
                // 也没东西可放。读到的存档永远优先，这里只在"第一次进"时灌。
                for (std::size_t i = 0; i < session.palette.size(); ++i) {
                    const mc::ItemId item = session.data.GetItemForBlock(session.palette[i]);
                    if (item == mc::NO_ITEM) {
                        continue;
                    }
                    session.state.inventory[i] = mc::MakeItemStack(session.data, item, session.data.GetItem(item).maxStackSize);
                }
                session.state.hotbar_index = 0;
                const int spawn_x = static_cast<int>(std::floor(meta->spawn.x));
                const int spawn_z = static_cast<int>(std::floor(meta->spawn.z));
                session.terrain_world.ensureAround(game::world::worldToChunk(spawn_x, game::CHUNK_SIZE_X),
                                           game::world::worldToChunk(spawn_z, game::CHUNK_SIZE_Z), 0);
                session.player.position = glm::vec3(static_cast<float>(spawn_x) + 0.5F,
                                            static_cast<float>(session.terrain_world.surfaceY(spawn_x, spawn_z) + 1),
                                            static_cast<float>(spawn_z) + 0.5F);
            }

            const int chunk_x =
                game::world::worldToChunk(static_cast<int>(std::floor(session.player.position.x)), game::CHUNK_SIZE_X);
            const int chunk_z =
                game::world::worldToChunk(static_cast<int>(std::floor(session.player.position.z)), game::CHUNK_SIZE_Z);
            session.terrain_world.ensureAround(chunk_x, chunk_z, radii.stream);
            session.terrain.sync(session.device, session.terrain_world);
            // 初始半径同步补齐；跑图改为后台生成，主线程只负责并入与建网格。
            session.terrain_world.setAsyncGeneration(true);

            session.state.world_seed = session.world_seed;
            session.state.selected_world_id = session.current_world_id;
            session.world_active = !session.current_world_dir.empty();
            spawnPigs(session.pigs, session.terrain_world, session.net_connected, session.world_seed, session.model_animation, session.player.position);
            // LOD 的单元缓存与生成器都绑定种子：换世界整块重建（图集/管线复用）。
            // 启动时 TerrainView 还没初始化（没有图集），等下面初始化完再建一次。
            if (session.terrain.ready()) {
                session.lod.shutdown();
                if (!session.lod.initialize(session.device, session.data, session.world_seed,
                                            session.terrain.atlasTexture())) {
                    g_log.warn("lod     : 初始化失败，远景 LOD 关闭");
                }
            }
            g_log.info("world   : {}（种子 {}；玩家 {:.1f}, {:.1f}, {:.1f}；方块改动 {} 处）", session.current_world_id,
                       session.world_seed, session.player.position.x, session.player.position.y, session.player.position.z,
                       session.terrain_world.edits().size());
            return true;
}

}  // namespace game::app