# AI_CONTEXT — Mycraft 交接说明（2026-12-12 · v0.5.0 已发布）

> 新对话先读这份，再读 `AGENTS.md`。内容以仓库当前 HEAD 为准。
> 如果你是接手工作的 AI：先跑 §1 的验收命令确认基线，再动代码。

## 0. 一分钟上手

- 仓库：`C:\Dev\projects\mycraft`（Windows 主仓），分支 **`main`**，HEAD `8c52563`（0.5.0 发布 + CHANGELOG）。
- **`v0.5.0` 已发布**：tag 指向 `8c52563`，已 push；GitHub Release 正文用 `CHANGELOG.md` 的 `[0.5.0]` 段。
- 工作树应干净；`git status` 是唯一真相（本仓库历史上多次出现"工具报成功但文件没落盘"，每次写完立刻查）。
- WSL 副本 `~/dev/mycraft` **不是 git 仓库**，靠 `scripts/wsl-verify.sh` 用 rsync 同步。
- 版本号在根 `CMakeLists.txt` 的 `project(mycraft VERSION 0.5.0)`；引擎版本 `MYCRAFT_ENGINE_VERSION` 同值。
- 引擎 `mycraft/`（命名空间 `mc`，C++23，**禁异常/RTTI**），游戏 `mycraft-game/`；第三方全静态。

## 1. 构建 / 测试 / 运行（验收脚本）

```powershell
# Windows（Release 是发布/验收口径）
cmake --preset windows-clang
cmake --build build\clang --config Release --parallel 1     # 严禁 >1，clang-cl 会 OOM 把宿主搞崩
ctest --test-dir build\clang -C Release --output-on-failure  # 必须带 -C，14 项
.\build\clang\Release\mc-smoke.exe --headless                # 应输出 ui : ok / pixels : ok
.\build\clang\Release\mc-smoke.exe --vulkan --headless
.\build\clang\Release\mycraft.exe --play --headless --frames 8 --vulkan --screenshot shot.png
```

```bash
# WSL / Linux（构建 + ctest + 软渲染截图一次跑完）
wsl -d Ubuntu -- bash /mnt/c/Dev/projects/mycraft/scripts/wsl-verify.sh
```

- 期望基线：构建 **0 warning**；`ctest` **14/14**；smoke GL/VK `ui : ok`、`pixels : ok`；截图 1280x720。
- `clang-tidy`：`.clang-tidy` 只开缺陷类（bugprone/performance/concurrency/clang-analyzer/cert），当前 **45 个非测试 .cpp 0 warning / 0 error**；跑法 `clang-tidy -p build\clang <file.cpp>`，并行数别太高。
- 打包：`scripts/package.ps1`（默认 Release）→ `dist/mycraft-v0.5.0-win64.zip`（exe×2 + DLL + assets + README/CHANGELOG）。
- 服务端：`mycraft-server.exe --world world_test --port 47811 --name Host`；客户端 `--play --connect 127.0.0.1`。
- 全部调试开关见 `--help`（`--host/--connect/--tp/--screenshot/--verify-light/--light-stress/--paused/--inventory/--hit-pig/--spawn-item/--frames/...`）。

## 2. 代码地图（改东西先看这里）

| 你想改 | 去这里 |
|---|---|
| 引擎总入口/日志/文件/平台 | `mycraft/src/{init,log,file,platform}.cpp`、`platform_win.cpp`、`platform_other.cpp`，开关在 `include/MyCraft/config.hpp` |
| RHI 接口 / GL / Vulkan | `include/MyCraft/rhi.hpp`、`src/{rhi,rhi_gl}.cpp`（GL 用 `backend_opengl.cpp`）、`src/backend_vulkan.cpp` + `vulkan_common.hpp`/`vulkan_swapchain.*`/`vma_raii.hpp` |
| 贴图/着色器/glTF | `src/{asset,gltf}.cpp`、`include/MyCraft/{asset,gltf}.hpp`；shader 在 `mycraft-game/shaders/`（CMake `mc_add_shaders`） |
| 场景合批/游戏循环调度 | `include/MyCraft/scene.hpp`、`mycraft-game/src/app/GameRun.cpp` |
| 地形/光照/流式/LOD | `game/world/TerrainWorld.*`、`TerrainView.*`、`ChunkMesher.*`、`LodRenderer.*`/`LodMath.h`、`game/server/WorldGenerator.*` |
| 存档/世界管理 | `game/app/{AppSettings,WorldStore}.cpp`（`level.json`/`player.json`/`blocks.bin`、`changes.json` 导入） |
| 联机 | `game/net/Protocol.h`（v1 消息）、`net/NetSession.*`、`GameRun.cpp` 的 syncNetwork/updateEntities |
| UI / 物品图标 / 语言 | `game/ui/Ui.cpp`、`game/world/{IconSheet,ModelRenderer,PlayerRenderer,ItemDropRenderer}.*`、`assets/lang/*.json`、`assets/data/**` |
| 生物 | `game/entity/PigWorld.*`（AI/受击/掉落）、`game/world/ModelRenderer.*`+`gltf.*`（模型/动画） |
| 两个入口 | `src/clientMain.cpp`（游戏，GameApp 剧本）、`src/serverMain.cpp`（无窗口专用服） |

新增方块/物品：`mycraft-game/assets/data/` 下 JSON + `textures/block/*.png` + `lang` 键；方块行为在 `game/data/GameData.h`（`tile_*` 字段）。
新增模块：引擎侧 `mycraft/`，游戏侧 `mycraft-game/`，**都要在 `mycraft/tests/` 或 `mycraft-game/tests/` 加 `mc-test-<module>`**（AGENTS 强制）。

## 3. 架构要点

- **引擎分层**：`mc-core`/`mc-data`/`mc-net`/`mc-window`/`mc-imgui`/`mc-ui`/`mc-asset`/`mc-rhi`(+`mc-rhi-impl`/`-gl`/`-vk`)，聚合目标 `mc`、`mc-headless`；公开头只依赖标准库 + glm。
- **RHI**：`IDevice` 纯虚；句柄 `BufferRef/TextureRef/PipelineRef/...` 带 generation；Scene 层只依赖 `rhi.hpp`。GL 用 UBO binding 2 模拟 push constant，VK 用原生 push constant。
- **Vulkan**：全量 Vulkan-Hpp `vk::raii`（instance/device/swapchain/VMA/命令池/描述符/同步对象/管线/采样器/view/surface/submit），**volk 已删**；Windows `/DELAYLOAD:vulkan-1.dll` + 运行期探测，缺 loader 自动回 GL；`MYCRAFT_VULKAN_GPU` 选卡，默认独显优先。单次命令缓冲用栈式 owner（可嵌套）。
- **游戏**：`clientMain → GameApp`（`game/app/GameApp.hpp` + `GameRun.cpp`）；`GameApp` 持有全部状态，事件/更新/渲染/存档分层；模块 `AppSettings/AppOptions/WorldStore/IconSheet/Pigs/WorldSession`。
- **世界/存档**：种子重生成 + 覆盖层 `blocks.bin`（12B 头 +16B/格，原子替换，10s 自动存）；`player.json`；旧 `changes.json` 自动导入；**无区块级持久化**。
- **联机**：1 字节消息类型 + 小端字段；host 权威（方块、掉落物、猪、玩家状态 20Hz）；加入补发快照；客户端位置插值 + Tab 名单；无聊天。
- **规范**：平台/模块开关只允许在 `config.hpp`（`kPlatformXxx/kEnableXxx` constexpr）；错误用 `std::expected`；接口 `string_view/span`；`nlohmann::JSON_NOEXCEPTION` + `accept()` 预校验；`std::format` 失败 terminate。

## 4. 已完成（0.5.0 全部内容）

地形流式/视距解耦 → 增量光照 → 水面动画 → captureFrame → 背包/暂停/HUD → 掉落物/手持/挥手 → 天空 → 猪模型/动画/AI/受击掉落 → 联机（玩家/方块/掉落物/猪）→ F3/F11 → 物品图标/最近邻 → LOD → AO/Mipmap/各向异性 → VSync/全屏热切 → 键位绑定 → 区块生成线程化（min fps 136→158）→ GameApp 拆分 → 静态发布/UTF-8/关异常/宏收敛 → vk_raii + 去 volk → Linux(WSL) 构建/测试/软渲染 → 文档/CHANGELOG/发布。

## 5. 已知问题 / 下一步（按优先级）

1. **性能**：GPU 剔除 + indirect（`indirect_buffer` 已就绪未接）；LOD 单元生成移到后台；区块网格化仍主线程。
2. **联机**：聊天；插值曲线（现为线性 mix）；`--host` 与 `mycraft-server` 逻辑重复，可抽 `ServerHost`。
3. **依赖**：`sdl3-image` → `stb_image`（丢 WebP/AVIF，少编一个依赖）。
4. **WSL GPU**：默认无 NVIDIA ICD（验的是 llvmpipe）；要 GPU 手动登记 `/usr/lib/wsl/lib` 的 ICD。
5. **内容**：更多生物、物品栏拖拽/合成、区块级持久化、音频、HUD 的 Player ID/服务器 tick 仍是 0。

## 6. 踩坑记录（都会再遇到）

- **clang 并行构建 OOM**：一律 `--parallel 1`。
- **PowerShell 多行替换不可靠**（CRLF/反引号/静默失败）：多行结构用 `edit`/整文件写。
- **`git status` 是唯一真相**：写完立刻查；本会话出现过多起"改动没落盘"。
- **ctest 必须 `-C <Config>`**；`mc-smoke` 单独跑。
- **git tag 创建/删除/移动/推送必须先问用户**（AGENTS）。
- **`.clang-tidy` 不要全量开风格项**：会产出近 2000 条机械噪声；风格交给 clang-format。
- **clang-tidy `--fix`** 只在"单检查+单文件"时可靠。
- **Edit 跨注释边界**会切掉 `/**`，改完读回。
- 行尾由 `.gitattributes` 强制 LF（`.ps1` 除外），CRLF 警告可忽略。
- Vulkan 退出期崩溃的三个根因：设备/窗口晚于 `mc::shutdown`、队列句柄先于设备析构、worker 未 join——现状已修，改析构顺序时注意。

## 7. 关键决策（为什么）

- 自写 glTF 核心解析而非 assimp（体积/构建/只支持 2.0 够用）。
- 关异常/RTTI：`std::expected` + JSON `accept()`；`std::format` 失败 terminate 属可接受。
- 全静态：用户要求"除 libc 外全静态"；Windows static CRT，Linux glibc/musl 两档（musl 未实测）。
- vk_raii + 删 volk：所有权清晰、少一层函数表；单次 staging 仍用即用即弃裸调用减少噪音。
- 覆盖层 `blocks.bin` 而非区块持久化：改动少、回放简单；旧数据自动迁移。
- 独立 `mycraft-server` 且保留 `--host`：方便专用服，同时单机可一键开房。

## 8. 常用命令

```powershell
git -C C:\Dev\projects\mycraft status --short
git -C C:\Dev\projects\mycraft log --oneline -5
ctest --test-dir C:\Dev\projects\mycraft\build\clang -C Release --parallel 1
& C:\Dev\projects\mycraft\build\clang\Release\mc-smoke.exe --headless
& C:\Dev\projects\mycraft\build\clang\Release\mc-smoke.exe --vulkan --headless
```
