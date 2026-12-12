// 把方块顶面贴图拼成 ImGui 用的物品图标表。
#pragma once

#include <MyCraft/data.hpp>

struct ImTextureData;

namespace game::app {

// 返回的 texture 已注册进 ImGui（WantCreate），由 ImGuiRenderer 负责上传。
[[nodiscard]] ImTextureData* buildBlockIconSheet(const mc::GameData& data, int& columns_out, int& rows_out);

}  // namespace game::app
