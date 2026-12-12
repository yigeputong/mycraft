#include <MyCraft/core.hpp>
#include <MyCraft/asset.hpp>
#include <MyCraft/data.hpp>
#include <MyCraft/imgui.hpp>
#include <MyCraft/imgui_renderer.hpp>
#include <MyCraft/platform.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <MyCraft/window.hpp>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_video.h>
#include <SDL3_image/SDL_image.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "game/entity/EntityWorld.h"
#include "game/entity/PigWorld.h"
#include "game/net/NetSession.h"
#include "game/net/Protocol.h"
#include "game/player/Player.h"
#include "game/server/WorldGenerator.h"
#include "game/ui/Ui.h"
#include "game/world/ModelRenderer.h"
#include "game/world/PlayerRenderer.h"
#include "game/world/Raycast.h"
#include "game/world/TerrainView.h"
#include "game/world/Sky.h"
#include "game/world/SkyRenderer.h"
#include "game/world/LodRenderer.h"
#include "game/world/ItemDropRenderer.h"
#include "game/world/TerrainView.h"
#include "game/world/TerrainWorld.h"


#include "game/app/IconSheet.h"

namespace game::app {

const mc::Logger g_log{"app"};

ImTextureData* buildBlockIconSheet(const mc::GameData& data, int& columns_out, int& rows_out) {
    constexpr int kCell = 16;
    constexpr int kColumns = 16;
    const int block_count = static_cast<int>(data.Count());
    const int rows = std::max(1, (block_count + kColumns - 1) / kColumns);

    auto* texture = IM_NEW(ImTextureData);
    texture->Create(ImTextureFormat_RGBA32, kColumns * kCell, rows * kCell);
    auto* pixels = static_cast<std::byte*>(texture->GetPixels());
    std::memset(pixels, 0, static_cast<std::size_t>(kColumns * kCell * rows * kCell * 4));

    const std::size_t sheet_width = static_cast<std::size_t>(kColumns * kCell);
    // 与图集同源：草方块/树叶是灰阶贴图，靠 tint 系数上色，图标也必须乘一遍。
    const std::unordered_map<std::string, std::string> tints = data.CollectTileTints();
    for (int id = 1; id < block_count; ++id) {
        const auto block = static_cast<mc::BlockId>(id);
        const std::string tile = data.Get(block).render.ForTop().tile;
        auto image = mc::loadImage(mc::assetPath("textures/block/" + tile + ".png"));
        if (!image || image->width <= 0 || image->height <= 0) {
            continue;
        }
        const auto tint_it = tints.find(tile);
        const glm::vec3 tint = tint_it == tints.end() ? glm::vec3(255.0F)
                                                       : game::world::TerrainView::tintFactor(tint_it->second);
        const float tint_r = tint.r / 255.0F;
        const float tint_g = tint.g / 255.0F;
        const float tint_b = tint.b / 255.0F;
        const int column = id % kColumns;
        const int row = id / kColumns;
        const std::size_t copy_width = static_cast<std::size_t>(std::min(static_cast<int>(image->width), kCell));
        const std::size_t copy_height = static_cast<std::size_t>(std::min(static_cast<int>(image->height), kCell));
        for (std::size_t y = 0; y < copy_height; ++y) {
            for (std::size_t x = 0; x < copy_width; ++x) {
                const std::size_t src = (y * static_cast<std::size_t>(image->width) + x) * 4;
                const std::size_t dst_x = static_cast<std::size_t>(column * kCell) + x;
                const std::size_t dst_y = static_cast<std::size_t>(row * kCell) + y;
                const std::size_t dst = (dst_y * sheet_width + dst_x) * 4;
                const auto channel = [](std::byte value, float gain) {
                    return static_cast<std::byte>(
                        std::clamp(static_cast<float>(std::to_integer<unsigned int>(value)) * gain, 0.0F, 255.0F));
                };
                pixels[dst + 0] = channel(image->rgba[src + 0], tint_r);
                pixels[dst + 1] = channel(image->rgba[src + 1], tint_g);
                pixels[dst + 2] = channel(image->rgba[src + 2], tint_b);
                pixels[dst + 3] = static_cast<std::byte>(image->rgba[src + 3]);
            }
        }
    }

    texture->SetStatus(ImTextureStatus_WantCreate);
    // 必须走 user texture 注册：ImGui 每帧会清空 PlatformIO.Textures 再从注册表重建。
    mc::imgui::registerUserTexture(texture);
    columns_out = kColumns;
    rows_out = rows;
    return texture;
}


}  // namespace game::app