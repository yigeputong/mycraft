#pragma once
#include <string>
#include <vector>

#include "game/data/Diagnostic.h"

namespace game::data {

class GameData;

class DataLoader {
public:
    // 扫描 <assetsRoot>/data/blocks/ 下的全部 .json，构建方块表并写入 out。
    // 约定：条目 id 由文件路径决定（blocks/stone.json → mycraft:stone），
    //       air 恒为 0，其余按 ResourceLocation 字典序从 1 分配。
    // 不抛异常、不打印，所有问题以 Diagnostic 返回。
    static std::vector<Diagnostic> Load(const std::string& assetsRoot, GameData& out);
};

// 把诊断按级别写进日志（stLogInfo / stLogWarning / stLogError）。
void LogDiagnostics(const std::vector<Diagnostic>& diagnostics);

}  // namespace game::data