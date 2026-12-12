# 0.3.3 兼容说明（0.5.0 基线）

> 本文件回答一件事：用 0.3.3（旧引擎客户端）玩过的世界，换到 0.5.0 之后还能不能打开、会丢什么。
> 0.5.0 的旧引擎客户端已删除，因此这里说的“0.3.3”指旧引擎时期的客户端与其生成的存档。

## 能直接打开的

- **关卡元数据**：`saves/<id>/level.json` 的 `version: 3`（`name / seed / lastPlayed / spawnX / spawnY / spawnZ`）。0.5.0 读同样字段，未知字段忽略。
- **地形**：v0.3.3 与 0.5.0 共用同一套 `server/WorldGenerator`（生物群系 / 密度函数 / 特征阶段），同种子生成结果一致，所以旧存档的世界形状不变。
- **方块贴图与数据**：`assets/data/blocks/*.json`、`assets/textures/block/*.png`、`assets/lang/*.json` 的路径与格式没有变，旧资源可直接用。

## 会自动迁移的

- **方块改动**：0.3.3 / 0.4.x 把改动存在 `saves/<id>/changes.json`（`{x,y,z,b}` 数组）。0.5.0 第一次打开该世界时若没有 `blocks.bin`，会读取 `changes.json` 导入这些格子（`b` 超出当前方块表的条目会被丢弃），随即写出一份 `blocks.bin` 覆盖层；之后只读 `blocks.bin`，旧文件不再使用，可以保留作备份。

## 会丢的（0.3.3 有、0.5.0 不读）

- **玩家存档**：0.3.3 的玩家数据在 `players/<name>.json` 或 `player.json` 之外的字段里；0.5.0 只读 `saves/<id>/player.json`（坐标/朝向/飞行/快捷栏/背包），没有就按出生列地表出生。
- **多人会话**：0.3.3 的协议与 0.5.0 的 v1 协议不互通，旧客户端无法连进 0.5.0 主机，反之亦然。
- **旧客户端绑定**：0.3.3 的按键绑定在旧 settings.json 的 `input.bindings`；0.5.0 用新 `settings.json` 的 `bindings`（动作名对齐旧 `kGameActions`），不会自动导入。

## 迁移步骤（手动）

1. 把 0.3.3 的存档目录整体拷到 0.5.0 的 `saves/` 下（目录名保持 `world_...`）。
2. 直接打开世界：`level.json` 为 `version: 3` 时会读取；`changes.json` 里的方块改动会自动导入并转存 `blocks.bin`（见日志 `blocks  : 旧 changes.json 导入 N 格（转存 blocks.bin）`）。
3. 更高版本（`version` > 3）的 `level.json` 会拒绝加载；需要时先降版本或手工改字段。
4. 玩家位置/背包如需保留，按 0.5.0 `player.json` 的字段手填（`position/yaw/pitch/flying/hotbar/inventory`）。

## 验证

```
build\clang\RelWithDebInfo\mycraft-next.exe --play --world <旧世界 id> --verify-light
build\clang\RelWithDebInfo\mycraft-next.exe --selftest --expect 0xaab6108e7bf29c8c
```
