# 0.5.0 发布检查单（草稿）

> 状态：**暂不发布**。用户决定"先补齐关键功能再发"，所以本文件先记录与旧引擎的逐项对比、
> 删除计划和发布前验证清单；删除旧引擎这一步**尚未执行**，等阻塞项清完再全部删。

## 结论

- 新客户端 `mycraft-next` 已经能完整走一遍：开菜单 → 进世界 → 走/挖/放 → 丢物品/手持 → 退出 → 重进还原。
- 与旧客户端相比仍缺：生物/粒子实体、联机、LOD、assimp 模型（生物/猪）；昼夜天空已补。
- 旧引擎代码（`mc-client`/`game-server`、`mycraft.cpp`/`Game.cpp` 那套）与 `mycraft-android` 一律保留到补齐之后。
- 2026-12-11 更新：掉落物、方块持久化、背包/暂停菜单/HUD、Q 丢出/手持方块、版本号 0.4.0→0.5.0 已完成；
  `README.md`、`CHANGELOG.md`、`scripts/package.ps1`、`.vscode/launch.json` 已按 `mycraft-next` 重写；
  联机按"0.5.0 单机版"处理（连接弹窗标灰并写明原因）。

## 功能对比（旧客户端 → 新客户端）

| 子系统 | 旧客户端 | 新客户端 | 状态 |
|---|---|---|---|
| 地形生成/网格 | 有 | 有（同一份 `game::server::TerrainGenerator`，种子 114514 下地形一致） | ✅ |
| 光照 | 有（整块重建、无 section） | 有（增量加/减 BFS、跨区块、`--verify-light` 可验） | ✅ 更强 |
| 挖/放 | 有 | 有（射线 + 不能塞进自己） | ✅ |
| 方块改动持久化 | `changes.json`（旧格式，每 10s 写） | `saves/<id>/blocks.bin`（覆盖层 + 按 seed 重生成） | ✅ |
| 玩家存档 | `level.json` + `players/<name>.json` | `level.json` + `player.json` | ✅ |
| 背包 | 27 格 + 快捷栏，可开 | 27 格 + 快捷栏，`E` 可开，拖拽/交换可用 | ✅ |
| 暂停菜单 | 有 | 有（`Esc`：继续/保存并退出/退出） | ✅ |
| 水面 | 静态贴图（旧 GLSL 有 timeOfDay，但新客户端不用旧着色器） | 动画（UV 扰动/漂移/高光） | ✅ |
| 双后端 | GL + VK | GL + VK，截图两套都通 | ✅ |
| HUD | F3 带完整数据 | 坐标/朝向/命中方块/区块数/时间已接真值 | ⚠ Player ID 恒 0 |
| 设置 | 全量字段（含 AO/Mipmap/各向异性） | 假开关已诚实化：LOD/AO/Mipmap/各向异性标灰并给说明；渲染距离上限跟 `kMaxViewDistance=8` 一致；VSync 在建设备时生效（改完重启）、启动全屏生效、`set_fullscreen` 运行中可用；API 切换仍提示重启 | ⚠ 已诚实化 |
| 联机 | 有（本地 MemoryTransport + 独立 server） | 无（`actions.connect` 是桩；连接弹窗已标灰并写明"0.5.0 单机"） | ❌ 0.5.0 按单机发布 |
| 掉落物 | 有 | 有（破坏掉落、重力碰撞、延迟拾取、同类先叠、300s 消失；`Q` 丢 1 个、`Shift/Ctrl+Q` 丢整组） | ✅ |
| 手持方块 | 有（assimp 模型 + 挥手） | 有（复用地形管线与图集，`--drop-test` 可验证） | ⚠ 无挥手动画 |
| 生物/粒子实体 | 有（pig.glb + PigAISystem） | 无 | ❌ 0.5.0 暂按单机无生物发布，需在说明里写清 |
| 手持/挥手/生物模型 | 有（assimp `pig.glb`） | 无 | ❌ 阻塞 |
| LOD | 有（LODManager，旧 lod.frag 未编译） | 无 | ❌ 待定 |
| 昼夜/天空 | 有（sky.frag 太阳/星空） | 有（`sky.vert/ sky.frag`：渐变/辉光/日盘/星空，一天 300s，`--tod` 可复现） | ✅ |
| 音频 | 无 | 无 | 两边都没有 |
| 语言切换 | 有 | 有（中/英即时切换） | ✅ |

## 发布前必须补齐（阻塞）

1. ~~**实体与掉落物**~~：掉落物已完成（`EntityWorld` + `ItemRenderer` 式小方块 + 拾取闭环，见提交 `d27f9cb`）；
   生物实体仍未做，0.5.0 按"单机无生物"发布，发布说明里写明。
2. ~~**联机**~~：0.5.0 按单机发布；连接弹窗里的地址/端口/按钮全部 `BeginDisabled`，
   并显示 `connect.unavailable`（中英双语："0.5.0 还没有实现联机"）。
3. ~~**设置诚实化**~~：已做——渲染距离滑块 2..8（`kMaxViewDistance`）；LOD/AO/Mipmap/各向异性控件 `BeginDisabled` + tooltip
   「0.5.0 暂未实现」；VSync 在 `createDevice` 时从 `settings.vsync` 生效（运行中切换标注"重启后生效"）；
   `settings.fullscreen` 启动即全屏（headless 跳过），`set_fullscreen` 回调仍可运行中切换。
4. ~~**版本号**~~：根 `CMakeLists.txt` 已改为 `0.5.0`（2026-12-11），`README.md`/`CHANGELOG.md` 同步。

## 删除旧引擎（未执行，待补齐后）

引擎侧（`refs-audit` 结论）：

- 删 `mycraft/include/MyCraft/{Engine.hpp, IGame.hpp, client/SceneRenderer.hpp, service/*, tool/*}`。
- 删 `mycraft/src/{Engine.cpp, service/, client/SceneRenderer.cpp, tool/}` 以及旧 `mycraft/lib/imgui*`
  （旧 `mc-client` 用的 ImGui 后端）。
- 删 `mycraft/CMakeLists.txt:10-130`（`mc-ecs`/`mc-core`/`mc-net`/`mc-client`）；`keep` 名字但换内容的：
  `include/game/core/BlockRegistryFwd.h`、`BlockRegistry.h`、`data/GameData.h`、`World.h`、`world/*`、
  `player/Player.h`、`server/{DensityFunction,DensityFunctionJson,WorldGenerator}.h`、`ui/Ui.h`、
  `include/MyCraft/ecs.hpp`、`main.hpp`、`mycraft/lib/imgui/`。

游戏侧：

- 删 `mycraft-game/src/{main.cpp, Game.cpp, ClientUI.cpp, client/*, core/BlockRegistry.cpp,
  core/LightEngine.cpp, server.cpp, serverMain.cpp, server/WorldSave.cpp, tool/SelfTest.cpp}`
  （`ui/` 属于新客户端，保留）。
- 删旧头：`Game.h`、`GameServer.h`、`Protocol.h`、`client/`、`core/{GameContext,LightEngine,Physics,RayCast}.h`、
  `core/ecs/`、`data/{DataLoader,ItemTypes}.h`、`server/{Components,ServerEntity,WorldSave}.h`、
  `tool/SelfTest.h`、孤儿 `core/{Entity,ResourceLocation}.h`、`data/Diagnostic.h`。
- 资产可删：`assets/shaders/src/`、`assets/models/pig.glb`、`assets/textures/entity/*`。

构建系统：

- 根 `CMakeLists.txt`：`MYCRAFT_BUILD_GAME` 去掉或改描述；`:87` 改 `if(MC_ENABLE_NET)`；删 assimp
  的 `find_package` 与 `vcpkg.json` 的 `game` 特性；删 `add_glsl_shader`/`shader_*`/`copy_assets`
  的旧目标；`copy_assets` 依赖改 `mycraft-next`（本次已先给 `mycraft-next` 加 POST_BUILD 兜底）。
- `CMakePresets.json`：删 `game` 特性与 android 预设；`vcpkg.json` 依赖删 assimp，net 的 `sdl3-net` 保留。
- `mycraft-android/`：仍指向 `mycraft/src/main.cpp` 与旧头，删除或重做后再决定；发布包不要带它。
- `.vscode/launch.json` 已重写为只指向 `mycraft-next` / `mc-smoke`；旧 `mycraft`/`mycraft-server` 的调试项随旧引擎删除一起移除（本次已先删掉）。

## 发布验证清单（每次候选版本跑一遍）

```powershell
cmake --build build\clang --config RelWithDebInfo --target mycraft-next
ctest --test-dir build\clang -C RelWithDebInfo --output-on-failure
cd build\clang\RelWithDebInfo
.\mc-smoke.exe --headless                 # 11 项 + 像素回读
.\mc-smoke.exe --vulkan --headless
.\mycraft-next.exe --play --headless      # GL，8 帧
.\mycraft-next.exe --play --headless --vulkan
.\mycraft.exe --selftest --expect 0xaab6108e7bf29c8c   # 旧引擎删除前
.\mycraft-next.exe --play --headless --shaft --verify-light
.\mycraft-next.exe --play --headless --world <id>       # 存档回归
```

## 已知小问题（不阻塞，但要记着）

- Vulkan 截图里动态字符串的最后一个字形偶尔损坏（疑与抓帧时机有关，未定位）。
- `--net` 在本机因 `WSAEACCES` 被系统拒绝绑定，只能看到 `SKIPPED`。
- 世界仍是"seed 重生成 + 方块覆盖层"，没有区块持久化；改过地形的大存档会一直带着覆盖层。
- 设置页的搜索框不过滤、语言 tab 文案沿用旧结构（审计记录，未改）。

## 专用服务端验证

```powershell
build\clang\RelWithDebInfo\mycraft-server.exe --world world_server_test --port 47811 --name Server
build\clang\RelWithDebInfo\mycraft-next.exe --play --headless --connect 127.0.0.1 --name Guest --frames 80
```
