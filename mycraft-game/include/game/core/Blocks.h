#pragma once
#include <map>

#include "game/data/GameData.h"
#include "game/data/ItemTypes.h"

namespace game {

// ==================== 组件类型 ====================
enum class DataComponentType : std::uint8_t {
    MaxStackSize,
};

// ==================== 组件值容器 ====================
class DataComponentMap {
public:
    void set(DataComponentType type, int value) { m_ints[type] = value; }
    const int* get(DataComponentType type) const {
        auto it = m_ints.find(type);
        return it == m_ints.end() ? nullptr : &it->second;
    }
    bool has(DataComponentType type) const { return m_ints.count(type) > 0; }

private:
    std::map<DataComponentType, int> m_ints;
};

// ==================== 物品堆叠 ====================
// type 是 ItemId，不是 BlockId。想知道它能不能放成方块，查 ItemDefinition::placeBlock。
struct ItemStack {
    data::ItemId type = data::NO_ITEM;
    int count = 0;
    DataComponentMap components;

    [[nodiscard]] int getMaxStackSize() const {
        if (auto* v = components.get(DataComponentType::MaxStackSize))
            return *v;
        return 64;
    }
    [[nodiscard]] bool isEmpty() const { return type == data::NO_ITEM || count <= 0; }
};

// 创建时把 max_stack_size 快照进组件表；网络与存档只传 type + count，
// 读回时再用 GameData 重新灌一次，避免组件表进序列化。
inline ItemStack MakeItemStack(const data::GameData& gameData, data::ItemId type, int count = 1) {
    ItemStack s;
    s.type = type;
    s.count = count;
    if (type != data::NO_ITEM) {
        const auto& def = gameData.GetItem(type);
        s.components.set(DataComponentType::MaxStackSize, def.maxStackSize);
    }
    return s;
}

// 序列化/反序列化后重新对齐组件表（count 也要夹到 max 以内）。
inline void RefreshItemStackComponents(const data::GameData& gameData, ItemStack& stack) {
    if (stack.type == data::NO_ITEM) {
        stack.count = 0;
        return;
    }
    const auto& def = gameData.GetItem(stack.type);
    stack.components.set(DataComponentType::MaxStackSize, def.maxStackSize);
    if (stack.count > def.maxStackSize)
        stack.count = def.maxStackSize;
}

// C -> S: 点击格子请求
struct ClickContainerPacket {
    int32_t stateId;  // 同步状态
    int16_t slot;     // 0-8 快捷栏, 9-35 主背包, -1 表示丢弃鼠标物品
    uint8_t button;   // 0=左键, 1=右键
    uint8_t mode;     // 0=普通点击, 4=丢弃 (Q)
};

}  // namespace game