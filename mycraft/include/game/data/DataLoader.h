#pragma once
#include <string>
#include <vector>

#include "game/data/Diagnostic.h"

namespace game::data {

class GameData;

class DataLoader {
public:
    // 扫描 <assetsRoot> 下的数据包并构建只读快照：
    //   data/blocks/*.json  → 方块表（条目 id 由文件路径决定，air 恒为 0）
    //   data/items/*.json   → 独立物品表
    //   lang/*.json         → 显示名语言表（可选，缺失不算错误）
    // 物品 id 分配顺序：先给 providesItem 的方块（按方块 id 顺序，即字典序），
    // 再给 items/ 下的独立物品（按 ResourceLocation 字典序），均从 1 开始，0 保留给 NO_ITEM。
    // 不抛异常、不打印，所有问题以 Diagnostic 返回。
    static std::vector<Diagnostic> Load(const std::string& assetsRoot, GameData& out);
};

// 把诊断按级别写进日志（stLogInfo / stLogWarning / stLogError）。
void LogDiagnostics(const std::vector<Diagnostic>& diagnostics);

}  // namespace game::data