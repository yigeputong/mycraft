# 0.5.0 发布候选：状态与验收

> 状态：**发布候选**。功能与旧客户端逐项对齐（见下表），旧引擎已删除，构建/测试/冒烟全绿。
> 未创建 tag：按用户要求，标签在真正发版时再打（见 `AGENTS.md` 的 tag 规则）。

## 与旧客户端的逐项对比

| 子系统 | 旧客户端 | 新客户端（0.5.0） | 状态 |
|---|---|---|---|
| 地形生成/网格 | 有 | 同种子同地形，分块流式 + 网格缓存 | ✅ |
| 光照 | 整块重建 | 增量加/减 BFS、跨区块传播、`--verify-light` 可验 | ✅ 更强 |
| 挖/放 | 有 | 有（射线，不能塞进自己）；联机下走服务器权威 | ✅ |
| 方块改动持久化 | `changes.json` | `saves/<id>/blocks.bin` 覆盖层（旧格式可自动导入一次） | ✅ |
| 玩家存档 | `level.json` + `players/*` | `level.json` + `player.json`（坐标/朝向/飞行/快捷栏/背包） | ✅ |
| 背包 | 27+9，可开 | 27+9，`E` 打开、拖拽/交换、物品图标 | ✅ |
| 游戏内设置 | 有 | `Esc`：返回游戏 / 保存并退出 / 应用 | ✅ |
| 手持方块 | 模型 + 挥手 | 复用图集的小方块 + 挥手动画 | ✅ |
| 掉落物 | 有 | 破坏/丢出掉落、重力碰撞、延迟拾取、同类先叠、300s 消失 | ✅ |
| 生物 | pig.glb + PigAISystem | glTF 加载/动画、猪行走 AI、受击掉血/击退/死亡掉猪排 | ✅ |
| 水面 | 静态贴图 | 顶点 UV 扰动 + 漂移 + 高光，push constant 传时间 | ✅ |
| 昼夜/天空 | sky.frag | 渐变/辉光/日盘/星空，一天 300s，`--tod` 可复现 | ✅ |
| LOD | LODManager（旧 lod.frag 未编译） | 环形 LOD，设置里的开关/距离生效，单元按帧预算生成 | ✅ |
| 联机 | 本地 MemoryTransport + 独立 server | `--host` 内建主机 + `mycraft-server` 专用进程；方块/掉落物/猪/玩家权威同步、插值、Tab 名单 | ✅ |
| 双后端 | GL + VK | GL + VK（Vulkan 已改 Vulkan-Hpp RAII、去 volk），截图两套都通 | ✅ |
| 设置 | 全量字段 | 渲染距离、FOV、LOD、AO/Mipmap/各向异性、VSync/全屏（运行中可切）、键位改绑、语言 | ✅ |
| 语言 | 中/英 | 中/英即时切换 | ✅ |
| 音频 | 无 | 无（两边都没有） | — |

仍与旧客户端有差异、但不阻塞发布的：

- HUD 的 `Player ID` 恒为 0（单人世界没有分配 id 的语义）。
- 世界是"种子重生成 + 方块覆盖层"，没有区块级持久化；大改地形会一直带着覆盖层。
- 联机没有聊天频道；服务器列表是手输地址。
- Vulkan 截图里动态字符串的最后一个字形偶尔损坏（疑与抓帧时机有关，未定位；只影响截图，不影响实时画面）。

## 验收清单（候选版本每次跑）

```powershell
cmake --preset windows-clang
cmake --build build\clang --config Release --parallel 1
ctest --test-dir build\clang -C Release --output-on-failure

cd build\clang\Release
.\mc-smoke.exe --headless                 # 全部用例 + 像素回读
.\mc-smoke.exe --vulkan --headless
.\mycraft.exe --play --headless           # GL，8 帧
.\mycraft.exe --play --headless --vulkan
.\mycraft.exe --play --headless --shaft --verify-light
.\mycraft.exe --play --headless --world <id>

.\scripts\package.ps1                     # dist\mycraft-v0.5.0-win64.zip
```

专用服务端联调：

```powershell
build\clang\Release\mycraft-server.exe --world world_server_test --port 47811 --name Server
build\clang\Release\mycraft.exe --play --headless --connect 127.0.0.1 --name Guest --frames 80
```

## 发版流程

1. 更新 `CHANGELOG.md` 与版本号（根 `CMakeLists.txt`）。
2. 跑上面的验收清单与 `scripts/package.ps1`。
3. 需要打 tag 时先向用户确认标签名与目标 commit（`AGENTS.md` 规定）。
