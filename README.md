# Mycraft

一个用 C++23 从零写起的类 Minecraft 体素游戏：引擎在 `mycraft/`，游戏在新客户端在 `mycraft-game/`（`mycraft-next` 目标）。

版本 **0.5.0** 对应新引擎的第一版可玩客户端。旧引擎、`mc-client`/`game-server` 与 `mycraft-android` 已在本版删除。

## 构成

| 目录 | 内容 |
| --- | --- |
| `mycraft/` | 引擎：日志/文件/平台/时钟、数据加载（方块/物品/语言）、窗口、ImGui、RHI（OpenGL + Vulkan 双后端）、资源加载、场景渲染图、net、冒烟测试 `mc-smoke` 与单元测试 |
| `mycraft-game/` | 游戏：客户端 `mycraft-next`（地形流式 + LOD、光照、水、挖放、存档、背包/暂停菜单、掉落物、联机、猪与战斗）与 `mc-test-*` 单元测试 |
| `docs/` | `DEVELOPMENT.md`（开发指南）、`ENGINE_API.md`（引擎 API 与后端约定）、`RELEASE_0.5.0.md`（发布检查单） |
| `AI_CONTEXT.md` | 给 AI 协作者的上下文快照（进度、调试开关、已知问题） |

## 构建

依赖：CMake ≥ 4.x、Ninja、LLVM/clang-cl、Vulkan SDK、vcpkg（Windows 上 `C:\Dev\vcpkg`），以及 `vcpkg.json` 里声明的包。

```powershell
# 配置（首次会拉取 vcpkg 依赖）
cmake --preset windows-clang

# 构建新客户端与冒烟测试
cmake --build build\clang --config RelWithDebInfo --target mycraft-next

# 单元测试（doctest + CTest，按模块拆分）
ctest --test-dir build\clang -C RelWithDebInfo --output-on-failure
```

**注意**：只构建 `mycraft-next` 不会刷新它旁边的 `assets/`；语言表/方块数据有改动时同时构建 `copy_assets`（现在已挂在 `mycraft-next` 的 POST_BUILD 上）。

## 运行

**平台**：Windows 已验证；Linux（GCC 13+/Clang 17+）与 macOS（AppleClang 15+）的预置与代码分支已就位，
但还没有 CI 验证——前置条件、各平台命令与已知未覆盖项见 [docs/PLATFORMS.md](docs/PLATFORMS.md)。

```powershell
cd build\clang\RelWithDebInfo
.\mycraft-next.exe                      # 主菜单
.\mycraft-next.exe --play --headless    # 无窗口跑 8 帧自检
.\mycraft-next.exe --play --headless --vulkan   # Vulkan 后端
.\mycraft-next.exe --help               # 全部调试开关
```

常用开关：`--play` 直接进世界、`--headless` 隐藏窗口、`--vulkan`、`--world <id>` 指定存档世界、`--tp x y z`、`--look yaw pitch`、`--dig`/`--place`、`--shaft`/`--pool`、`--screenshot <png> --screenshot-frame N`、`--radius`/`--view`、`--verify-light`、`--time <秒>`。

游戏内：WASD 移动、空格跳、F 飞行、左键挖/右键放、1-9 或滚轮切快捷栏、E 背包、Esc 暂停。

## 测试

- `mc-smoke.exe`：渲染/资源/网络/UI 冒烟（`--headless`、`--vulkan`、`--screenshot`、`--net`）。
- `mc-test-*`：core / ecs / platform / data / asset / scene / world / entity 八个模块的 doctest 用例，用 CTest 驱动。

## 当前状态与已知缺口

已完成：双后端渲染、地形生成与区块流式、增量光照、水面动画、方块改动持久化（`saves/<id>/blocks.bin`）、玩家存档（`player.json`）、背包/暂停菜单/HUD、掉落物与拾取（`Q` 丢出）、手持方块、Vulkan 截图、隐藏窗口 headless、单元测试与冒烟测试。

未完成：联机（0.5.0 单机版，连接弹窗已标灰）、生物/粒子、LOD、昼夜天空、物品图标与合成、区块级持久化；音频旧客户端也没有。详见 `docs/RELEASE_0.5.0.md`。

## 专用服务端（`mycraft-server`）

`mycraft-server` 是不开窗口的独立主机：自己加载世界、跑玩家/方块/掉落物/猪的权威逻辑，客户端用 `--connect` 连入。

```powershell
build\clang\RelWithDebInfo\mycraft-server.exe --world <世界目录名> --port 47811 --name Server
build\clang\RelWithDebInfo\mycraft-next.exe --play --connect 127.0.0.1
```

`--host` 仍保留（客户端兼任主机，适合快速联机）；两者的协议与权威逻辑是同一套 `NetSession`。
